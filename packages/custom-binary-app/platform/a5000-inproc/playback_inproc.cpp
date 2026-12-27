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
//  * The JPEG markers and TIFF offsets identify the metadata and thumbnail.
//    Two small windows cover the common headers and skip the rest of the
//    MakerNote and the main image scan.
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
#include "gallery_index.h"
#include "kept_buffers.h"
#include "playback_ops.h"

#include <dirent.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <limits>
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
    return p ? p : malloc(n);
}
void *keptOnly(size_t n) {
    pthread_mutex_lock(&g_keptMutex);
    void *p = g_kept.get(n);
    pthread_mutex_unlock(&g_keptMutex);
    return p;
}
void *keptScratchOnly(size_t n) {
    pthread_mutex_lock(&g_keptMutex);
    void *p = g_kept.scratch(n);
    pthread_mutex_unlock(&g_keptMutex);
    return p;
}
void keptPut(void *p) {
    pthread_mutex_lock(&g_keptMutex);
    const bool reused = g_kept.put(p);
    pthread_mutex_unlock(&g_keptMutex);
    if (!reused) free(p);
}

bool (*playbackStopping)() = 0;
__thread int *previewCancel;
int previewCancelled() {
    return (previewCancel && __sync_fetch_and_add(previewCancel, 0)) ||
           (playbackStopping && playbackStopping());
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
bool fileSlice(uint64_t at, size_t n) {
    const uint64_t offLimit = std::numeric_limits<off_t>::max();
    const uint64_t indexLimit = std::numeric_limits<unsigned>::max();
    const uint64_t limit = offLimit < indexLimit ? offLimit : indexLimit;
    return at <= limit && n <= limit - at;
}
bool readImage(int fd, unsigned char *b, size_t n, uint64_t at) {
    return fileSlice(at, n) && readChunks(PreviewReader{fd}, b, n, (off_t)at, decodeBeat);
}
// Half-size Y, Cb and Cr plus a single shared input/output buffer.
// Once the entropy scan finishes, conversion can overwrite the compressed
// bytes. The common 1920x1080 camera preview needs 2,580,480 bytes in all.
enum { kPreviewBytes = 800 * 480 * 4 };
bool previewBlockReserved;

void *previewResult(size_t bytes) {
    if (bytes > kPreviewBytes) return 0;
    // With an incomplete startup reserve, borrow only the missing preview
    // block's allowance and size it to the requested output.
    return previewBlockReserved ? keptOnly(kPreviewBytes) : malloc(bytes);
}
bool keepDecodeBuffers() {
    const bool y = g_kept.add(960 * 544);
    const bool cb = g_kept.add(480 * 544);
    const bool cr = g_kept.add(480 * 544);
    previewBlockReserved = g_kept.add(kPreviewBytes);
    njSetAlloc(keptGet, keptPut);
    njInit();
    return y && cb && cr && previewBlockReserved;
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
    bool print;                     // named in the DPOF print order
    bool attr, prot;                // prot (the read-only attribute) has been read
    unsigned char stemLength;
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
    unsigned       tiffOffset, tiffSize; // EXIF APP1's TIFF section, or the ARW header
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

class ImageHeader {
public:
    enum { PAGE = 4096 };
    explicit ImageHeader(int fd) : fd_(fd), next_(0) { windows_[0].len = windows_[1].len = 0; }

    const unsigned char *get(unsigned at, unsigned n) {
        if (n > PAGE || !fileSlice(at, n)) return 0;
        for (int i = 0; i < 2; ++i) {
            const Window &w = windows_[i];
            if (w.len >= n && at >= w.at && at - w.at <= w.len - n)
                return w.data + (at - w.at);
        }
        Window &w = windows_[next_++ & 1];
        unsigned start = at & ~(PAGE - 1u);
        if (at - start > PAGE - n) start = at;
        const ssize_t got = PreviewReader{fd_}(w.data, PAGE, start);
        w.at = start;
        w.len = got > 0 ? (unsigned)got : 0;
        if (w.len >= n && at - start <= w.len - n) {
            decodeBeat();
            return w.data + (at - start);
        }
        // A short read may have stopped before the requested field.
        w.at = at;
        w.len = readImage(fd_, w.data, n, at) ? n : 0;
        return w.len ? w.data : 0;
    }

private:
    struct Window { unsigned at, len; unsigned char data[PAGE]; };
    Window windows_[2];
    int fd_;
    unsigned next_;
};

struct TiffSource {
    ImageHeader *file;
    const unsigned char *memory;
    unsigned start, size;
    bool bounds(unsigned at, unsigned n) const { return at <= size && n <= size - at; }
    const unsigned char *get(unsigned at, unsigned n) const {
        if (!bounds(at, n)) return 0;
        return memory ? memory + at : file->get(start + at, n);
    }
};

static bool sonySweepPanorama(const TiffSource &t, unsigned at, unsigned size, bool be) {
    static const char header[] = "SONY DSC \0\0\0";
    const unsigned headerSize = sizeof header - 1;
    if (size < headerSize + 2 || !t.bounds(at, size)) return false;
    const unsigned char *note = t.get(at, headerSize + 2);
    if (!note || memcmp(note, header, headerSize)) return false;
    unsigned entries = rd16(note + headerSize, be);
    if (entries > (size - headerSize - 2) / 12) return false;
    unsigned off = at + headerSize + 2;
    for (unsigned i = 0; i < entries; ++i, off += 12) {
        const unsigned char *field = t.get(off, 12);
        if (!field) return false;
        if (rd16(field, be) == 0xb041 && rd16(field + 2, be) == 3 && rd32(field + 4, be) == 1)
            return rd16(field + 8, be) == 34; // Sony ExposureMode: Sweep Panorama.
    }
    return false;
}

// Parse one IFD at buf[ifd] (tiff base = buf[0], length n). Collects, where present:
//  thumbnail (0x0201/0x0202), Exif sub-IFD ptr (0x8769), date (0x9003/0x0132),
//  dims (0xA002/0xA003 PixelXY, else 0x0100/0x0101 ImageWidth/Length). Returns next IFD.
static unsigned exifIfd(const TiffSource &t, unsigned ifd, bool be,
                        JpegMeta *m, unsigned *exifSub, unsigned *orientation) {
    const unsigned char *count = t.get(ifd, 2);
    if (!count) return 0;
    unsigned cnt = rd16(count, be), e = ifd + 2;
    for (unsigned i = 0; i < cnt; i++, e += 12) {
        const unsigned char *field = t.get(e, 12);
        if (!field) return 0;
        unsigned tag = rd16(field, be), typ = rd16(field + 2, be), num = rd32(field + 4, be);
        const unsigned char *vp = field + 8;
        switch (tag) {
            case 0x0110: {
                static const char model[] = "ILCE-5000";
                unsigned off = rd32(vp, be);
                if (exifSub && typ == 2 && num == sizeof model) {
                    const unsigned char *name = t.get(off, sizeof model);
                    if (name && !memcmp(name, model, sizeof model)) m->a5000 = true;
                }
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
                if (typ == 7) m->panorama |= sonySweepPanorama(t, note, num, be);
                break;
            }
            case 0xA002: m->exW = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break;  // PixelXDimension
            case 0xA003: m->exH = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break;  // PixelYDimension
            case 0x0100: if (!m->exW) m->exW = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break; // ImageWidth
            case 0x0101: if (!m->exH) m->exH = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break; // ImageLength
            case 0x9003: case 0x0132:
                if (typ == 2 && num >= 19 && !m->date[0]) {
                    unsigned off = rd32(vp, be);
                    const unsigned char *date = t.get(off, 19);
                    if (date) {
                        memcpy(m->date, date, 19);
                        m->date[19] = 0;
                    }
                }
                break;
            default: break;
        }
    }
    const unsigned char *next = t.get(e, 4);
    return next ? rd32(next, be) : 0;
}

static void parseTiff(const TiffSource &t, JpegMeta *m) {
    const unsigned char *h = t.get(0, 8);
    if (!h || t.size <= 8) return;
    bool be = (h[0] == 'M');
    if ((be && h[1] != 'M') || (!be && (h[0] != 'I' || h[1] != 'I')) || rd16(h + 2, be) != 42) return;
    unsigned ifd0 = rd32(h + 4, be), exifSub = 0;
    unsigned ifd1 = exifIfd(t, ifd0, be, m, &exifSub, &m->orientation);
    if (m->thL) { m->pvO = m->thO; m->pvL = m->thL; m->thO = m->thL = 0; }   // ARW: IFD0 names the preview
    if (exifSub) exifIfd(t, exifSub, be, m, 0, 0);       // PixelXY / DateTimeOriginal
    if (ifd1) exifIfd(t, ifd1, be, m, 0, &m->thumbnailOrientation);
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
        if (marker == 0xe1 && length >= 16 && !memcmp(jpeg + at + 2, "Exif\0\0", 6)) {
            JpegMeta own = {};
            const TiffSource t = {0, jpeg + at + 8, 0, (unsigned)length - 8};
            parseTiff(t, &own);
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
        const unsigned size = rd32(t + at + 16 + 4, be);
        const uint64_t offset = uint64_t(base) + rd32(t + at + 16 + 8, be);
        if (!fileSlice(offset, size)) return;
        m->pvL = size;
        m->pvO = (unsigned)offset;
        return;
    }
}

// Follow the JPEG marker offsets, then the TIFF directories. ARW files have
// the same directories at offset zero.
static void streamJpeg(ImageHeader &head, JpegMeta *m) {
    memset(m, 0, sizeof *m);
    const unsigned char *h = head.get(0, 4);
    if (!h) return;
    if (!memcmp(h, "II*\0", 4) || !memcmp(h, "MM\0*", 4)) {
        m->tiffSize = kApp1Max;
    } else if (h[0] == 0xFF && h[1] == 0xD8) {
        unsigned p = 2;
        for (int guard = 0; guard < 64; guard++) {
            h = head.get(p, 4);
            if (!h || h[0] != 0xFF) break;
            const unsigned mk = h[1];
            if (mk == 0xD9 || mk == 0xDA) break;                               // EOI / SOS
            if (mk == 0x01 || (mk >= 0xD0 && mk <= 0xD7)) { p += 2; continue; } // standalone
            const int blen = rd16(h + 2, true) - 2;
            if (blen < 0) break;
            const unsigned body = p + 4;
            if (mk == 0xE1 && blen >= 14 && !m->tiffSize) {
                const unsigned char *s = head.get(body, 6);
                if (s && !memcmp(s, "Exif\0\0", 6)) {
                    m->tiffOffset = body + 6;
                    m->tiffSize = blen - 6;
                }
            } else if (mk == 0xE2 && blen >= 12 && !m->pvL) {
                const int want = blen < 256 ? blen : 256;
                const unsigned char *s = head.get(body, want);
                if (s && !memcmp(s, "MPF\0", 4)) parseMpf(s + 4, want - 4, body + 4, m);
            } else if ((mk == 0xC0 || mk == 0xC1 || mk == 0xC2) && blen >= 5) {
                const unsigned char *s = head.get(body, 5);
                if (s) { m->sofH = rd16(s + 1, true); m->sofW = rd16(s + 3, true); }
            }
            p = body + blen;
        }
    }
    if (m->tiffSize) parseTiff(TiffSource{&head, 0, m->tiffOffset, m->tiffSize}, m);
}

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

enum { kMaxSampleColumns = 1280 };
struct SampleColumn { unsigned short first, width, chroma; };

static SampleColumn sampleColumn(int x, int sw, int dw, int cw) {
    const int first = x * sw / dw, end = (x + 1) * sw / dw;
    return SampleColumn{(unsigned short)first, (unsigned short)(end - first),
                        (unsigned short)(first * cw / sw)};
}

static inline uint32_t rgbaWord(unsigned r, unsigned g, unsigned b) {
    return r | (g << 8) | (b << 16) | 0xff000000u;  // little-endian ARM RGBA
}

static inline unsigned boxMean(unsigned sum, unsigned count) {
    return count == 1 ? sum : count == 2 ? sum >> 1 : count == 4 ? sum >> 2 : sum / count;
}

// Decode the baseline JPEG in [jpg,len] and box-downscale into a fresh RGBA buffer
// no larger than maxW x maxH (aspect preserved). Returns false on any failure.
static bool decodeToRgba(const unsigned char *jpg, int len, int maxW, int maxH,
                         MediaImage *out, unsigned orientation = 1, bool reserveOutput = false) {
    njSetRowHook(decodeBeat);
    njInit();
    njSetAlloc(keptScratchOnly, keptPut);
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
    const size_t bytes = (size_t)dw * dh * 4;
    uint32_t *px = (uint32_t *)(reserveOutput ? previewResult(bytes) : malloc(bytes));
    if (!px) { njDone(); return false; }
    const bool unscaled = sw == dw && sh == dh;
    const bool mapColumns = !unscaled && dw <= kMaxSampleColumns;
    SampleColumn columns[kMaxSampleColumns];
    if (mapColumns)
        for (int x = 0; x < dw; ++x) columns[x] = sampleColumn(x, sw, dw, 0);
    for (int y = 0; y < dh; y++) {
        ptrdiff_t offset = layout.first + y * layout.yStep;
        if (previewCancelled()) { keptPut(px); njDone(); return false; }
        decodeBeat();                          // 8 rows of a new buffer once took 12 s (input/0004 s5.4)
        if (unscaled) {
            const unsigned char *in = src + (size_t)y * sw * comp;
            if (comp == 3) {
                for (int x = 0; x < dw; ++x, in += 3, offset += layout.xStep)
                    px[offset] = rgbaWord(in[0], in[1], in[2]);
            } else {
                for (int x = 0; x < dw; ++x, ++in, offset += layout.xStep)
                    px[offset] = rgbaWord(*in, *in, *in);
            }
            continue;
        }
        const int sy0 = (int)((long)y * sh / dh), sy1 = (int)((long)(y + 1) * sh / dh);
        for (int x = 0; x < dw; x++, offset += layout.xStep) {
            const SampleColumn col = mapColumns ? columns[x] : sampleColumn(x, sw, dw, 0);
            unsigned r = 0, g = 0, b = 0;
            for (int yy = sy0; yy < sy1; yy++) {
                const unsigned char *sp = src + ((size_t)yy * sw + col.first) * comp;
                for (int xx = 0; xx < col.width; xx++, sp += comp) {
                    if (comp == 3) { r += sp[0]; g += sp[1]; b += sp[2]; }
                    else           { r += sp[0]; g += sp[0]; b += sp[0]; }
                }
            }
            const unsigned count = (sy1 - sy0) * col.width;
            px[offset] = rgbaWord(boxMean(r, count), boxMean(g, count), boxMean(b, count));
        }
    }
    njDone();
    out->w = layout.w; out->h = layout.h; out->px = reinterpret_cast<unsigned char *>(px);
    return true;
}

// The 1920x1080 preview: decoded at half size, then averaged down to maxW x maxH straight from the
// Y, Cb and Cr planes. The caller transfers the input allocation only on success.
struct FileRgba {
    struct Span {
        unsigned short from, until;
        unsigned sum[3];
    } spans[kMaxSampleColumns];
    int fd, maxW, maxH, destW, destH, destRow, sourceY0, sourceY1;
    unsigned orientation;
    uint64_t inputOffset;
    bool thumb;
    unsigned char *pixels;
    RgbaOrientation layout;

    static int read(void *state, unsigned char *data, int size, int offset) {
        FileRgba &s = *static_cast<FileRgba *>(state);
        return readImage(s.fd, data, size, s.inputOffset + offset);
    }

    int prepare(int w, int h) {
        destW = w;
        destH = h;
        fitImage(&destW, &destH, maxW, maxH, orientation);
        if (destW > int(sizeof spans / sizeof spans[0])) return 0;
        const size_t bytes = size_t(destW) * destH * 4;
        pixels = (unsigned char *)(thumb ? malloc(bytes) : previewResult(bytes));
        if (!pixels) return 0;
        layout = orientRgba(destW, destH, orientation);
        for (int x = 0; x < destW; ++x) {
            spans[x] = Span{(unsigned short)(x * w / destW),
                            (unsigned short)((x + 1) * w / destW), {0, 0, 0}};
        }
        destRow = sourceY0 = 0;
        sourceY1 = h / destH;
        return 1;
    }

    static int accept(void *state, int y, int w, int h, const unsigned char *rgb) {
        FileRgba &s = *static_cast<FileRgba *>(state);
        if (previewCancelled()) return 0;
        if (y < 0) return s.prepare(w, h);
        for (int x = 0; x < s.destW; ++x) {
            Span &span = s.spans[x];
            for (int j = span.from; j < span.until; ++j) {
                const unsigned char *p = rgb + 3 * j;
                span.sum[0] += p[0];
                span.sum[1] += p[1];
                span.sum[2] += p[2];
            }
        }
        if (y + 1 != s.sourceY1) return 1;
        const int height = s.sourceY1 - s.sourceY0;
        const ptrdiff_t row = s.layout.first + s.destRow * s.layout.yStep;
        for (int x = 0; x < s.destW; ++x) {
            Span &span = s.spans[x];
            unsigned char *p = s.pixels + 4 * (row + x * s.layout.xStep);
            const unsigned count = height * (span.until - span.from);
            for (int i = 0; i < 3; ++i) {
                p[i] = (unsigned char)boxMean(span.sum[i], count);
                span.sum[i] = 0;
            }
            p[3] = 255;
        }
        s.sourceY0 = s.sourceY1;
        s.sourceY1 = (++s.destRow + 1) * h / s.destH;
        return 1;
    }
};

__attribute__((noinline))
bool decodeFileRgba(int fd, uint64_t at, int size, int maxW, int maxH, unsigned orientation,
                    bool thumb, unsigned maxPixels, MediaImage *out) {
    if (size < 1 || !fileSlice(at, (size_t)size)) return false;
    FileRgba state;
    state.fd = fd;
    state.maxW = maxW;
    state.maxH = maxH;
    state.orientation = orientation;
    state.thumb = thumb;
    state.inputOffset = at;
    state.pixels = 0;
    njSetAlloc(keptScratchOnly, keptPut);
    njSetRowHook(decodeBeat);
    const bool ok = njDecodeStream(size, FileRgba::read, FileRgba::accept, &state, maxPixels) == NJ_OK &&
                    state.pixels && state.destRow == state.destH;
    njDone();
    if (!ok) {
        keptPut(state.pixels);
        return false;
    }
    out->w = state.layout.w;
    out->h = state.layout.h;
    out->px = state.pixels;
    return true;
}

static inline unsigned previewChannel(int fixed) {
#if defined(__ARM_ARCH_7A__)
    unsigned result;
    // Saturate the shifted fixed-point channel in one ARMv7 instruction.
    __asm__("usat %0, #8, %1, asr #8" : "=r"(result) : "r"(fixed));
    return result;
#else
    const int v = fixed >> 8;
    return v < 0 ? 0 : v > 255 ? 255 : (unsigned)v;
#endif
}

static inline uint32_t previewRgba(int y, int cb, int cr) {
    const unsigned r = previewChannel(y + 359 * cr);
    const unsigned g = previewChannel(y - 88 * cb - 183 * cr);
    const unsigned b = previewChannel(y + 454 * cb);
    return rgbaWord(r, g, b);
}

template<bool TwoRows>
static void renderSmallPreviewRow(uint32_t *out, ptrdiff_t offset, ptrdiff_t step, int width,
                            const SampleColumn *columns, const unsigned char *y0, const unsigned char *y1,
                            const unsigned char *cb, const unsigned char *cr) {
    for (int x = 0; x < width; ++x, offset += step) {
        const SampleColumn &column = columns[x];
        const int first = column.first, last = first + column.width - 1;
        // A one-pixel box repeats its sample, so both widths share one shift.
        int sum = y0[first] + y0[last];
        if (TwoRows) sum += y1[first] + y1[last];
        const int y = (sum << (TwoRows ? 6 : 7)) + 128;
        out[offset] = previewRgba(y, cb[column.chroma] - 128, cr[column.chroma] - 128);
    }
}

static bool decodePreview(unsigned char *jpg, int len, size_t capacity, int maxW, int maxH,
                          MediaImage *out, unsigned orientation) {
    njSetRowHook(decodeBeat);                // this takes long enough for the heartbeat (input/0004)
    njInit();
    njSetAlloc(keptScratchOnly, keptPut);
    njSetScale(1); njSetPlanes(1);
    int w, h, st, cw = 0, ch = 0, cst = 0;
    const unsigned char *py = 0, *pb = 0, *pr = 0;
    if (njDecode(jpg, len) == NJ_OK && njHasPairedChroma() && (py = njGetPlane(0, &w, &h, &st)) != 0) {
        pb = njGetPlane(1, &cw, &ch, &cst); pr = njGetPlane(2, &cw, &ch, &cst);
    }
    if (!py || w < 1 || h < 1) { njDone(); return false; }
    int dw = w, dh = h;
    fitImage(&dw, &dh, maxW, maxH, orientation);
    RgbaOrientation layout = orientRgba(dw, dh, orientation);
    // The preview is reused across fit and zoom. Scale and chroma offsets repeat on each row.
    if (dw > kMaxSampleColumns) { njDone(); return false; }
    SampleColumn columns[kMaxSampleColumns];
    for (int x = 0; x < dw; ++x) columns[x] = sampleColumn(x, w, dw, cw);
    if ((size_t)dw * dh * 4 > capacity) { njDone(); return false; }
    uint32_t *px = reinterpret_cast<uint32_t *>(jpg); // input allocation is now free to reuse
    const bool smallColumns = w <= 2 * dw;
    const bool color = pb && pr;
    for (int y = 0; y < dh; y++) {
        int sy0 = (int)((long)y * h / dh), sy1 = (int)((long)(y + 1) * h / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        const size_t chromaRow = color ? (size_t)(sy0 * ch / h) * cst : 0;
        const unsigned char *cb = color ? pb + chromaRow : 0, *cr = color ? pr + chromaRow : 0;
        const unsigned char *y0 = py + (size_t)sy0 * st;
        const int rows = sy1 - sy0;
        ptrdiff_t offset = layout.first + y * layout.yStep;
        if (previewCancelled()) { njDone(); return false; }
        decodeBeat();                          // 8 rows of a new buffer once took 12 s (input/0004 s5.4)
        // At panel and zoom sizes the box is usually 1x1, 2x1, 1x2 or 2x2.
        // These cases only need a few loads and an exact power-of-two divide.
        if (smallColumns && rows <= 2 && color) {
            if (rows == 1) renderSmallPreviewRow<false>(px, offset, layout.xStep, dw, columns, y0, 0, cb, cr);
            else renderSmallPreviewRow<true>(px, offset, layout.xStep, dw, columns, y0, y0 + st, cb, cr);
            continue;
        }
        for (int x = 0; x < dw; x++, offset += layout.xStep) {
            const SampleColumn &col = columns[x];
            int sum = 0;
            for (int yy = 0; yy < rows; yy++) {
                const unsigned char *line = y0 + (size_t)yy * st + col.first;
                for (int xx = 0; xx < col.width; xx++) sum += line[xx];
            }
            const int count = rows * col.width;
            const int yScaled = count == 1 ? sum << 8 : count == 2 ? sum << 7 :
                                count == 4 ? sum << 6 : (sum << 8) / count;
            const int u = color ? cb[col.chroma] - 128 : 0;
            const int v = color ? cr[col.chroma] - 128 : 0;
            px[offset] = previewRgba(yScaled + 128, u, v);
        }
    }
    njDone();
    out->w = layout.w; out->h = layout.h; out->px = jpg;
    return true;
}

static unsigned embeddedFileOrientation(ImageHeader &head, unsigned at, unsigned size) {
    const unsigned char *soi = head.get(at, 2);
    if (!soi || soi[0] != 0xff || soi[1] != 0xd8) return 0;
    for (unsigned pos = 2; pos + 4 <= size;) {
        const unsigned char *h = head.get(at + pos, 4);
        if (!h || h[0] != 0xff) break;
        const unsigned marker = h[1];
        if (marker == 0xff) { ++pos; continue; }
        if (marker == 0xd9 || marker == 0xda) break;
        pos += 2;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        const unsigned length = rd16(h + 2, true);
        if (length < 2 || length > size - pos) break;
        if (marker == 0xe1 && length >= 16) {
            const unsigned char *magic = head.get(at + pos + 2, 6);
            if (magic && !memcmp(magic, "Exif\0\0", 6)) {
                const TiffSource t = {&head, 0, at + pos + 8, length - 8};
                JpegMeta meta = {};
                parseTiff(t, &meta);
                if (meta.orientation) return meta.orientation;
            }
        }
        pos += length;
    }
    return 0;
}

struct FilePreview {
    struct Column {
        unsigned short first, width, chroma;
        short cb, cr;
        uint64_t sum;
    } columns[kMaxSampleColumns];
    int fd, maxW, maxH, destW, destH, destRow, sourceY0, sourceY1;
    unsigned inputOffset, orientation;
    uint32_t *pixels;
    RgbaOrientation layout;

    static int read(void *state, unsigned char *data, int size, int offset) {
        FilePreview &s = *static_cast<FilePreview *>(state);
        return readImage(s.fd, data, size, uint64_t(s.inputOffset) + offset);
    }

    bool prepare(int w, int h, int cw) {
        destW = w;
        destH = h;
        fitImage(&destW, &destH, maxW, maxH, orientation);
        if (destW > int(sizeof columns / sizeof columns[0])) return false;
        const size_t bytes = size_t(destW) * destH * 4;
        pixels = reinterpret_cast<uint32_t *>(previewResult(bytes));
        if (!pixels) return false;
        layout = orientRgba(destW, destH, orientation);
        for (int x = 0; x < destW; ++x) {
            const int start = x * w / destW, stop = (x + 1) * w / destW;
            columns[x] = Column{(unsigned short)start, (unsigned short)(stop - start),
                                (unsigned short)(start * cw / w), 0, 0, 0};
        }
        destRow = sourceY0 = 0;
        sourceY1 = h / destH;
        return true;
    }

    static int accept(void *state, int row, int w, int h, int cw, const unsigned char *const *line) {
        FilePreview &s = *static_cast<FilePreview *>(state);
        if (previewCancelled()) return 0;
        if (row < 0) return s.prepare(w, h, cw);
        for (int x = 0; x < s.destW; ++x) {
            Column &c = s.columns[x];
            if (row == s.sourceY0 && cw) {
                c.cb = line[1][c.chroma] - 128;
                c.cr = line[2][c.chroma] - 128;
            }
            for (int j = 0; j < c.width; ++j) c.sum += line[0][c.first + j];
        }
        if (row + 1 != s.sourceY1) return 1;
        const int height = s.sourceY1 - s.sourceY0;
        ptrdiff_t pos = s.layout.first + s.destRow * s.layout.yStep;
        for (int x = 0; x < s.destW; ++x, pos += s.layout.xStep) {
            Column &c = s.columns[x];
            const int count = height * c.width;
            s.pixels[pos] = previewRgba((int)((c.sum << 8) / count) + 128, c.cb, c.cr);
            c.sum = 0;
        }
        s.sourceY0 = s.sourceY1;
        s.sourceY1 = (++s.destRow + 1) * h / s.destH;
        return 1;
    }
};

__attribute__((noinline))
static bool decodeFilePreview(int fd, unsigned at, int size, int maxW, int maxH,
                              unsigned orientation, MediaImage *out) {
    if (size < 1 || !fileSlice(at, (size_t)size)) return false;
    FilePreview state;
    state.fd = fd;
    state.inputOffset = at;
    state.maxW = maxW;
    state.maxH = maxH;
    state.orientation = orientation;
    state.pixels = 0;
    njSetAlloc(keptScratchOnly, keptPut);
    njSetRowHook(decodeBeat);
    const bool ok = njDecodePlaneStream(size, FilePreview::read, FilePreview::accept,
                                        &state, ~0u) == NJ_OK &&
                    state.pixels && state.destRow == state.destH;
    njDone();
    if (!ok) {
        keptPut(state.pixels);
        return false;
    }
    out->w = state.layout.w;
    out->h = state.layout.h;
    out->px = reinterpret_cast<unsigned char *>(state.pixels);
    return true;
}

// ======================= the Media provider ==================================
class InprocMedia : public Media, private a5kinproc::PbSource {
public:
    InprocMedia(const char *root, a5kinproc::Engine *eng)
        : eng_(eng), turnedFrom_(0), only_(-1), previewActive_(false), previewStopping_(false), previewRunning_(false),
          previewReady_(false), previewCancel_(0), n_(0) {
        pthread_mutex_init(&previewMutex_, 0);
        pthread_cond_init(&previewChanged_, 0);
        previewRequest_.index = -1;
        memset(&previewImage_, 0, sizeof previewImage_);
        strncpy(root_, root, sizeof root_ - 1); root_[sizeof root_ - 1] = 0;
        a5kinproc::avchdStep = decodeBeat;
        a5kinproc::avchdCancel = previewCancelled;
        prefetchReady_ = keepDecodeBuffers();
        scan(root_);
    }
    ~InprocMedia() {
        cancelPreview(true);
        pthread_cond_destroy(&previewChanged_);
        pthread_mutex_destroy(&previewMutex_);
        g_kept.clear();                       // the gallery is closed: no image is in use
    }

    // pictures taken in this session (stock capture) appear when the gallery opens again (boot/0029 s5)
    void refresh() { cancelPreview(true); n_ = 0; only_ = -1; scan(root_); }
    void show(int kind) { cancelPreview(true); n_ = 0; only_ = kind; scan(root_); }

    int  count() { return n_; }

    int  find(const MediaEntry &w) {                       // from the listing, no file is opened
        for (int i = 0; i < n_; i++)
            if (ent_[i].movie == w.movie && ent_[i].folderNo == w.folderNo && ent_[i].fileNo == w.fileNo &&
                !strncmp(ent_[i].name, w.name, sizeof w.name - 1) && !strncmp(ent_[i].folder, w.folder, sizeof w.folder - 1)) return i;
        return -1;
    }

    bool canPrefetch() const { return prefetchReady_; }

    bool info(int i, MediaEntry *e) {
        if (i < 0 || i >= n_) return false;
        if (!ent_[i].meta) fillMeta(ent_[i]);
        return describe(i, e);
    }

    bool describe(int i, MediaEntry *e) {
        if (i < 0 || i >= n_) return false;
        Entry &en = ent_[i];
        if (!en.attr) {
            en.attr = true;
            en.prot = isProtected(en);
        }
        memset(e, 0, sizeof *e);
        strncpy(e->name, en.name, sizeof e->name - 1);
        strncpy(e->folder, en.folder, sizeof e->folder - 1);
        e->folderNo = en.folderNo; e->fileNo = en.fileNo;
        e->w = en.w; e->h = en.h; e->size = en.size;
        e->year = en.year; e->mon = en.mon; e->day = en.day;
        e->hour = en.hour; e->min = en.min; e->sec = en.sec;
        e->movie = en.movie; e->raw = en.raw; e->prot = en.prot; e->print = en.print; e->panorama = en.panorama;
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
        if (i < 0 || i >= n_ || previewCancelled() || !out) return PREVIEW_MISSING;
        pthread_mutex_lock(&previewMutex_);
        PreviewState state = PREVIEW_LOADING;
        if (previewRequest_.index == i && previewRequest_.w == maxW &&
            previewRequest_.h == maxH && previewRequest_.thumb == thumb) {
            if (previewReady_) {
                if (previewRequest_.entry.meta && !ent_[i].meta) ent_[i] = previewRequest_.entry;
                *out = previewImage_;
                previewImage_.px = 0;
                previewRequest_.index = -1;
                previewReady_ = false;
                state = out->px ? PREVIEW_READY : PREVIEW_MISSING;
            }
        } else {
            discardPreview();
            if (previewActive_ || startPreviewThread()) {
                // The worker gets its own copy and never reads the gallery index.
                previewRequest_ = PreviewRequest{i, maxW, maxH, thumb, ent_[i]};
                pthread_cond_signal(&previewChanged_);
            } else state = PREVIEW_MISSING;
        }
        pthread_mutex_unlock(&previewMutex_);
        return state;
    }

    void cancelPreview(bool wait) {
        pthread_mutex_lock(&previewMutex_);
        discardPreview();
        const bool stop = wait && previewActive_;
        if (stop) {
            previewStopping_ = true;
            pthread_cond_signal(&previewChanged_);
        }
        pthread_mutex_unlock(&previewMutex_);
        if (stop) {
            pthread_join(previewThread_, 0);
            previewActive_ = previewStopping_ = false;
        }
    }

    bool load(int i, int maxW, int maxH, bool thumb, MediaImage *out) {
        if (i < 0 || i >= n_) return false;
        cancelPreview(false);
        pthread_mutex_lock(&previewMutex_);
        const bool busy = previewRunning_;
        pthread_mutex_unlock(&previewMutex_);
        return !busy && loadEntry(ent_[i], maxW, maxH, thumb, out);
    }

private:
    bool startPreviewThread() {
        pthread_attr_t attr;
        if (pthread_attr_init(&attr) != 0) return false;
        previewActive_ = pthread_attr_setstacksize(&attr, 128 * 1024) == 0 &&
                         pthread_create(&previewThread_, &attr, previewThreadMain, this) == 0;
        pthread_attr_destroy(&attr);
        return previewActive_;
    }

    // The caller holds previewMutex_. A new request can replace the slot while
    // the worker is still leaving the previous read or MCU row.
    void discardPreview() {
        previewRequest_.index = -1;
        previewReady_ = false;
        if (previewRunning_) __sync_lock_test_and_set(&previewCancel_, 1);
        release(&previewImage_);
    }

    static void *previewThreadMain(void *arg) {
        static_cast<InprocMedia *>(arg)->runPreviewThread();
        return 0;
    }

    void runPreviewThread() {
        previewCancel = &previewCancel_;
        pthread_mutex_lock(&previewMutex_);
        while (!previewStopping_) {
            if (previewRequest_.index < 0 || previewReady_) {
                pthread_cond_wait(&previewChanged_, &previewMutex_);
                continue;
            }
            PreviewRequest request = previewRequest_;
            previewRunning_ = true;
            previewCancel_ = 0;
            pthread_mutex_unlock(&previewMutex_);

            MediaImage image = {};
            njSetCancelHook(previewCancelled);
            loadEntry(request.entry, request.w, request.h, request.thumb, &image);
            njSetCancelHook(0);

            pthread_mutex_lock(&previewMutex_);
            previewRunning_ = false;
            if (previewCancelled()) release(&image);
            if (!previewCancel_) {
                previewRequest_.entry = request.entry;
                previewImage_ = image;
                previewReady_ = true;
            }
        }
        pthread_mutex_unlock(&previewMutex_);
        previewCancel = 0;
    }

    // Stills use the embedded preview or EXIF thumbnail. Movies use their sidecar or AV index.
    static bool loadEntry(Entry &en, int maxW, int maxH, bool thumb, MediaImage *out) {
        if (maxW < 4 || maxH < 4 || !out) return false;
        out->px = 0; out->w = out->h = 0;
        if (previewCancelled()) return false;
        long t0 = nowMs(), readMs = 0;
        if (en.movie) {
            bool got = loadThm(en.path, maxW, maxH, thumb, out);
            long ms = nowMs() - t0;
            if (ms >= 1500) uicore::logf("media: slow load %s %ld ms", en.name, ms);
            return got;
        }

        int fd = open(en.path, O_RDONLY);
        if (fd < 0) return false;
        decodeBeat();
        long openMs = nowMs() - t0;
        ImageHeader head(fd);
        JpegMeta m; streamJpeg(head, &m);
        if (!en.meta && !previewCancelled()) {
            struct stat st;
            if (fstat(fd, &st) == 0) en.size = (unsigned)st.st_size;
            setMeta(en, m);
        }
        decodeBeat();
        long headMs = nowMs() - t0;

        bool ok = false;
        // --- full-screen view: the embedded preview ---
        if (!thumb && m.pvL > 4 && m.pvL <= kPrevMaxBytes && fileSlice(m.pvO, m.pvL)) {
            size_t capacity = (size_t)maxW * maxH * 4;
            if (capacity < kPreviewBytes) capacity = kPreviewBytes;
            if (capacity < m.pvL) capacity = m.pvL;
            unsigned char *pv = (unsigned char *)keptOnly(capacity);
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
            if (!ok && !previewCancelled()) {
                unsigned orientation = embeddedFileOrientation(head, m.pvO, m.pvL);
                if (!orientation && m.a5000) orientation = m.orientation;
                ok = decodeFilePreview(fd, m.pvO, m.pvL, maxW, maxH, orientation, out);
            }
        }
        // --- grid, or no preview: the EXIF embedded thumbnail ---
        const uint64_t thumbOffset = uint64_t(m.tiffOffset) + m.thO;
        if (!ok && !previewCancelled() && m.thL >= 3 && m.thL <= kThumbMaxBytes &&
            m.thO <= m.tiffSize && m.thL <= m.tiffSize - m.thO && fileSlice(thumbOffset, m.thL)) {
            const unsigned at = (unsigned)thumbOffset;
            unsigned char *largeThumb = 0;
            const unsigned char *tj = 0;
            if (m.thL <= ImageHeader::PAGE) {
                tj = head.get(at, m.thL);
            } else {
                largeThumb = (unsigned char *)keptScratchOnly(m.thL);
                if (largeThumb && readImage(fd, largeThumb, m.thL, at)) tj = largeThumb;
            }
            if (tj && tj[0] == 0xFF && tj[1] == 0xD8) {
                unsigned orientation = embeddedOrientation(tj, (int)m.thL);
                if (!orientation) orientation = m.thumbnailOrientation;
                if (!orientation && m.a5000) orientation = m.orientation;
                ok = decodeToRgba(tj, (int)m.thL, maxW, maxH, out, orientation, !thumb);
            }
            keptPut(largeThumb);
            if (!ok && !previewCancelled()) {
                unsigned orientation = embeddedFileOrientation(head, at, m.thL);
                if (!orientation) orientation = m.thumbnailOrientation;
                if (!orientation && m.a5000) orientation = m.orientation;
                ok = decodeFileRgba(fd, at, (int)m.thL, maxW, maxH, orientation, thumb, ~0u, out);
            }
        }
        // --- fallback: decode the MAIN image, only when provably small ---
        if (!ok && !previewCancelled() && !en.raw) {
            const int w = m.sofW, h = m.sofH;
            const bool fits = w > 0 && h > 0 && h <= kMainMaxPix / w;
            struct stat st; bool haveSz = (fstat(fd, &st) == 0);
            if (fits &&
                haveSz && st.st_size > 0 && st.st_size <= kMainMaxFile) {
                if (w * h <= 320 * 240 && st.st_size <= kThumbMaxBytes) {
                    unsigned char *jpg = (unsigned char *)keptScratchOnly((size_t)st.st_size);
                    if (jpg && readImage(fd, jpg, (size_t)st.st_size, 0))
                        ok = decodeToRgba(jpg, (int)st.st_size, maxW, maxH, out, m.orientation, !thumb);
                    keptPut(jpg);
                }
                if (!ok && !previewCancelled())
                    ok = decodeFileRgba(fd, 0, (int)st.st_size, maxW, maxH, m.orientation, thumb, kMainMaxPix, out);
            }
        }
        close(fd);
        long all = nowMs() - t0;
        if (all >= 1500) uicore::logf("media: slow load %s %ld ms (open %ld | head %ld | preview read %ld | decode %ld)",
                                      en.name, all, openMs, headMs - openMs, readMs, all - headMs - readMs);
        return ok;
    }

    // MAH0xxxx.MP4 -> MAH0xxxx.THM, a plain 160x120 JPEG the stock writes after the recording
    static bool loadThm(const char *path, int maxW, int maxH, bool thumb, MediaImage *out) {
        if (hasExt(path, ".MTS")) {
            unsigned char *b = (unsigned char *)keptScratchOnly(a5kinproc::AVCHD_THUMB_MAX);
            int n = b ? a5kinproc::avchdThumb(path, b) : 0;
            bool ok = n > 0 && decodeToRgba(b, n, maxW, maxH, out, 1, !thumb);
            keptPut(b);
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
            unsigned char *b = (unsigned char *)keptScratchOnly((size_t)st.st_size);
            ok = b && readImage(fd, b, (size_t)st.st_size, 0) && decodeToRgba(b, (int)st.st_size, maxW, maxH, out, 1, !thumb);
            keptPut(b);
            if (!ok && !previewCancelled())
                ok = decodeFileRgba(fd, 0, (int)st.st_size, maxW, maxH, 1, thumb, ~0u, out);
        }
        close(fd);
        return ok;
    }

public:
    void release(MediaImage *img) { if (img && img->px) { keptPut(img->px); img->px = 0; img->w = img->h = 0; } }

    // Every change of the card is made by the camera's own file models (playback_ops.cpp).
    bool canEdit() const { return true; }
    bool editBegin(int edit, const int *items, int count) {
        cancelPreview(true);
        if (edit == EDIT_ROTATE) turnedFrom_ = orientation(items[0]);
        return a5kinproc::editBegin(eng_, edit, items, count, this);
    }
    void editStatus(MediaJob *out) { a5kinproc::editStatus(eng_, out); }
    void editEnd() { a5kinproc::editEnd(eng_); }
    bool movieOpen(int i) {
        a5kinproc::PbFile f;
        cancelPreview(true);
        return locate(i, &f) && a5kinproc::movieOpen(eng_, f);
    }
    void movieStatus(MovieStatus *out) { a5kinproc::movieStatus(eng_, out); }
    void movieCommand(int command) { a5kinproc::movieCommand(eng_, command); }
    void movieClose() { a5kinproc::movieClose(eng_); }
    int  pref(int which) { return a5kinproc::playbackPref(eng_, which); }
    void setPref(int which, int value) { a5kinproc::setPlaybackPref(eng_, which, value); }
    void closed() { a5kinproc::playbackClosed(eng_); }

private:
    struct PreviewRequest {
        int index, w, h;
        bool thumb;
        Entry entry;
    };
    pthread_mutex_t previewMutex_;
    pthread_cond_t previewChanged_;
    pthread_t previewThread_;
    bool previewActive_, previewStopping_, previewRunning_, previewReady_;
    int previewCancel_;
    PreviewRequest previewRequest_;
    MediaImage previewImage_;
    bool prefetchReady_;
    a5kinproc::Engine *eng_;
    unsigned turnedFrom_;          // EXIF orientation before a rotation
    int   only_;                   // MediaView to list, -1 = the camera's View Mode
    int   n_;
    char  root_[256];
    Entry ent_[kMaxEntries];

    static int viewOf(const Entry &e) { return !e.movie ? VIEW_STILLS : hasExt(e.name, ".MP4") ? VIEW_MP4 : VIEW_AVCHD; }
    // Stills and MP4 files are made read-only; an AVCHD clip is marked in its playlist.
    static bool isProtected(const Entry &e) {
        struct stat st;
        if (viewOf(e) == VIEW_AVCHD) return a5kinproc::avchdProtected(e.path);
        return stat(e.path, &st) == 0 && !(st.st_mode & 0222);
    }
    bool locate(int i, a5kinproc::PbFile *out) {
        if (i < 0 || i >= n_) return false;
        out->mode = viewOf(ent_[i]);
        return stockPosition(i, out->mode, &out->group, &out->item);
    }
    static unsigned orientationOf(const char *path) {
        int fd = open(path, O_RDONLY);
        if (fd < 0) return 0;
        JpegMeta m;
        ImageHeader head(fd);
        streamJpeg(head, &m);
        close(fd);
        return m.orientation;
    }
    unsigned orientation(int i) const { return orientationOf(ent_[i].path); }
    bool changed(int i, int edit) {
        struct stat st;
        const bool there = stat(ent_[i].path, &st) == 0;
        if (edit == EDIT_DELETE) return !there;
        if (!there) return false;
        switch (edit) {
            case EDIT_PROTECT:   return isProtected(ent_[i]);
            case EDIT_UNPROTECT: return !isProtected(ent_[i]);
            case EDIT_PRINT: case EDIT_UNPRINT:
                readPrintOrder();
                return ent_[i].print == (edit == EDIT_PRINT);
            case EDIT_ROTATE:    return orientation(i) != turnedFrom_;
        }
        return true;
    }

    // MISC/AUTPRINT.MRK, the DPOF order the camera writes: <IMG SRC = "../DCIM/100MSDCF/DSC00001.JPG">
    void readPrintOrder() {
        char p[sizeof root_ + 24], line[256];
        const char *sl = strrchr(root_, '/');
        for (int i = 0; i < n_; ++i) ent_[i].print = false;
        snprintf(p, sizeof p, "%.*s/MISC/AUTPRINT.MRK", sl ? (int)(sl - root_) : 0, root_);
        FILE *f = fopen(p, "r");
        if (!f) return;
        while (fgets(line, sizeof line, f)) {
            const char *dir = strstr(line, "DCIM/");
            if (!strstr(line, "IMG SRC") || !dir) continue;
            const char *name = strchr(dir += 5, '/');
            const char *end = name ? strchr(++name, '"') : 0;
            if (!end) continue;
            const int dirLen = (int)(name - 1 - dir), nameLen = (int)(end - name);
            for (int i = 0; i < n_; ++i) {
                Entry &e = ent_[i];
                if (e.movie || strncasecmp(e.name, name, nameLen) || e.name[nameLen] ||
                    strncasecmp(e.folder, dir, dirLen) || e.folder[dirLen]) continue;
                e.print = true;
                break;
            }
            uicore::beat();
        }
        fclose(f);
    }

    // ---- enumeration ------------------------------------------------------
    uint16_t order_[kMaxEntries];  // scratch indices for the 4000-entry cap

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
    void addFile(const char *folder, int folderNo, const char *fname) {
        bool jpg = hasExt(fname, ".JPG") || hasExt(fname, ".JPEG");
        bool raw = hasExt(fname, ".ARW");
        bool mov = hasExt(fname, ".MP4") || hasExt(fname, ".MTS") || hasExt(fname, ".MOV") || hasExt(fname, ".M2TS");
        if (!jpg && !raw && !mov) return;
        Entry &e = ent_[n_];
        memset(&e, 0, sizeof e);
        if (snprintf(e.path, sizeof e.path, "%s/%s", folder, fname) >= (int)sizeof e.path) return;
        strncpy(e.name, fname, sizeof e.name - 1);
        strncpy(e.folder, strrchr(folder, '/') ? strrchr(folder, '/') + 1 : folder, sizeof e.folder - 1);
        e.folderNo = folderNo; e.fileNo = fileNoOf(fname);
        e.movie = mov; e.raw = raw;
        e.stemLength = strrchr(fname, '.') - fname;
        n_++;
    }

    void scanFolder(const char *folderPath, int folderNo) {
        DIR *d = opendir(folderPath);
        if (!d) return;
        int first = n_;
        unsigned seen = 0;
        struct dirent *de;
        while (n_ < kMaxEntries && (de = readdir(d))) {
            if ((++seen & 63) == 0) uicore::beat();
            if (de->d_name[0] == '.') continue;
            addFile(folderPath, folderNo, de->d_name);
        }
        closedir(d);
        a5kinproc::hidePairedRaw(ent_ + first, n_ - first, strlen(folderPath) + 1, order_, uicore::beat);
        uicore::beat();
    }

    void scan(const char *root) {
        DIR *d = opendir(root);
        if (d) {
            struct dirent *de;
            while (n_ < kMaxEntries && (de = readdir(d))) {
                if (de->d_name[0] == '.') continue;
                int fno = 0;
                if (!isDcfFolder(de->d_name, &fno)) continue;
                char sub[256];
                if (snprintf(sub, sizeof sub, "%s/%s", root, de->d_name) >= (int)sizeof sub) continue;
                struct stat st;
                if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) scanFolder(sub, fno);
            }
            closedir(d);
        }
        if (n_ < kMaxEntries) scanMovies(root);  // A movie-only card may have no DCIM directory.
        int discovered = n_;
        a5kinproc::orderGallery(ent_, n_, order_, mtimeOf, uicore::beat);
        const int kind = only_ >= 0 ? only_ : pref(PREF_VIEW_MODE);
        if (kind >= VIEW_STILLS && kind < VIEW_DATE) {
            int kept = 0;
            for (int i = 0; i < n_; ++i)
                if (viewOf(ent_[i]) == kind) { if (kept != i) ent_[kept] = ent_[i]; ++kept; }
            n_ = kept;
        }
        readPrintOrder();
        uicore::logf("media: DCIM '%s' -> %d item(s) (%d ARW hidden by JPG), oldest-first", root, n_, discovered - n_);
    }

    // Stock recordings live beside DCIM: MP_ROOT/<nnn>ANV01/*.MP4 and PRIVATE/AVCHD/BDMV/STREAM/*.MTS.
    void scanMovies(const char *root) {
        const char *sl = strrchr(root, '/');
        int len = sl ? (int)(sl - root) : 0;
        char p[256];
        if (snprintf(p, sizeof p, "%.*s/PRIVATE/AVCHD/BDMV/STREAM", len, root) < (int)sizeof p) scanFolder(p, 0);
        if (n_ == kMaxEntries || snprintf(p, sizeof p, "%.*s/MP_ROOT", len, root) >= (int)sizeof p) return;
        DIR *d = opendir(p);
        if (!d) return;
        struct dirent *de; int fno;
        while (n_ < kMaxEntries && (de = readdir(d))) {
            if (!isDcfFolder(de->d_name, &fno)) continue;
            char sub[256];
            if (snprintf(sub, sizeof sub, "%s/%s", p, de->d_name) < (int)sizeof sub) scanFolder(sub, fno);
        }
        closedir(d);
    }
    static long mtimeOf(Entry &e) {
        struct stat st;
        if (!e.mtime) e.mtime = stat(e.path, &st) == 0 ? (long)st.st_mtime : 1;
        return e.mtime;
    }
    // ---- lazy metadata (dims + date + size) -------------------------------
    void fillMeta(Entry &e) {
        e.meta = true;
        e.w = e.h = 0; e.size = 0;
        struct stat st;
        const bool there = stat(e.path, &st) == 0;
        if (there) e.size = (unsigned)st.st_size;
        if (e.movie) {                                   // the end of the recording; the card keeps local time
            struct tm t;
            if (there && gmtime_r(&st.st_mtime, &t)) {
                e.year = t.tm_year + 1900; e.mon = t.tm_mon + 1; e.day = t.tm_mday;
                e.hour = t.tm_hour; e.min = t.tm_min; e.sec = t.tm_sec;
            }
            return;
        }
        int fd = open(e.path, O_RDONLY);
        if (fd < 0) return;
        ImageHeader head(fd);
        JpegMeta m; streamJpeg(head, &m);
        setMeta(e, m);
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
void setPlaybackStopPredicate(bool (*stopping)()) { playbackStopping = stopping; }
uicore::Media *createInprocMedia(Engine *eng) { return new InprocMedia(resolveDcimRoot(), eng); }
}
