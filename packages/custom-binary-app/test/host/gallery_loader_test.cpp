// Compile this file with nanojpeg.c, avchd_thumb.cpp and uicore/src/log.cpp.
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <vector>

namespace {

pthread_mutex_t readMutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t readChanged = PTHREAD_COND_INITIALIZER;
bool holdNextRead, readHeld;
size_t readBytes;
unsigned readCalls;
int started, joined;
std::atomic<bool> terminalStop(false);

ssize_t measuredRead(int fd, void *buf, size_t size, off_t at) {
    pthread_mutex_lock(&readMutex);
    ++readCalls;
    if (holdNextRead) {
        readHeld = true;
        pthread_cond_signal(&readChanged);
        while (holdNextRead) pthread_cond_wait(&readChanged, &readMutex);
    }
    pthread_mutex_unlock(&readMutex);
    const ssize_t got = pread(fd, buf, size, at);
    if (got > 0) {
        pthread_mutex_lock(&readMutex);
        readBytes += (size_t)got;
        pthread_mutex_unlock(&readMutex);
    }
    return got;
}

int measuredCreate(pthread_t *thread, const pthread_attr_t *attr, void *(*entry)(void *), void *arg) {
    const int err = pthread_create(thread, attr, entry, arg);
    if (!err) ++started;
    return err;
}

int measuredJoin(pthread_t thread, void **result) {
    const int err = pthread_join(thread, result);
    if (!err) ++joined;
    return err;
}

} // namespace

#define pread measuredRead
#define pthread_create measuredCreate
#define pthread_join measuredJoin
#include "playback_inproc.cpp"
#include "playback_stubs.h"
#undef pthread_join
#undef pthread_create
#undef pread

namespace {

using namespace uicore;
typedef std::vector<unsigned char> Bytes;
int failures;

void check(const char *name, bool pass) {
    printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    failures += !pass;
}

void le(Bytes &b, unsigned at, unsigned v, unsigned n) {
    for (unsigned i = 0; i < n; ++i, v >>= 8) b[at + i] = (unsigned char)v;
}

void tag(Bytes &b, unsigned at, unsigned name, unsigned type, unsigned count, unsigned value) {
    le(b, at, name, 2);
    le(b, at + 2, type, 2);
    le(b, at + 4, count, 4);
    le(b, at + 8, value, 4);
}

void marker(Bytes &jpeg, unsigned char id, const Bytes &data) {
    const unsigned size = data.size() + 2;
    jpeg.push_back(0xff);
    jpeg.push_back(id);
    jpeg.push_back((unsigned char)(size >> 8));
    jpeg.push_back((unsigned char)size);
    jpeg.insert(jpeg.end(), data.begin(), data.end());
}

Bytes grayJpeg(unsigned char width) {
    Bytes jpg = {0xff, 0xd8};
    Bytes quant(65, 1);
    quant[0] = 0;
    marker(jpg, 0xdb, quant);
    marker(jpg, 0xc0, Bytes{8, 0, 8, 0, width, 1, 1, 0x11, 0});
    Bytes huffman(36, 0);
    huffman[1] = huffman[19] = 1;
    huffman[18] = 0x10; // DC zero and EOB each use the one-bit code zero.
    marker(jpg, 0xc4, huffman);
    marker(jpg, 0xda, Bytes{1, 1, 0, 0, 63, 0});
    jpg.insert(jpg.end(), {0, 0xff, 0xd9}); // at most three 8x8 blocks
    return jpg;
}

Bytes withExif(unsigned char width, unsigned orientation) {
    const Bytes thumbnail = grayJpeg(width);
    const unsigned ifd1 = 40955, thumb = 41008;
    Bytes tiff(thumb + thumbnail.size(), 0);
    memcpy(&tiff[0], "II*\0", 4);
    le(tiff, 4, 8, 4);
    le(tiff, 8, 3, 2);
    tag(tiff, 10, 0x0110, 2, 10, 50);
    tag(tiff, 22, 0x0112, 3, 1, orientation);
    tag(tiff, 34, 0x8769, 4, 1, 64);
    le(tiff, 46, ifd1, 4);
    memcpy(&tiff[50], "ILCE-5000", 10);
    le(tiff, 64, 2, 2);
    tag(tiff, 66, 0x9003, 2, 20, 100);
    tag(tiff, 78, 0x927c, 7, 39000, 512);
    memcpy(&tiff[100], "2026:12:25 12:34:56", 20);
    memcpy(&tiff[512], "SONY DSC \0\0\0", 12);
    le(tiff, 524, 1, 2);
    tag(tiff, 526, 0xb041, 3, 1, 34);
    le(tiff, ifd1, 2, 2);
    tag(tiff, ifd1 + 2, 0x0201, 4, 1, thumb);
    tag(tiff, ifd1 + 14, 0x0202, 4, 1, thumbnail.size());
    memcpy(&tiff[thumb], &thumbnail[0], thumbnail.size());

    Bytes app1 = {'E', 'x', 'i', 'f', 0, 0};
    app1.insert(app1.end(), tiff.begin(), tiff.end());
    Bytes jpg = {0xff, 0xd8};
    marker(jpg, 0xe1, app1);
    jpg.insert(jpg.end(), thumbnail.begin() + 2, thumbnail.end());
    return jpg;
}

bool writeImage(const char *path, const Bytes &data) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const bool ok = fwrite(&data[0], 1, data.size(), f) == data.size();
    return fclose(f) == 0 && ok;
}

bool waitForRead() {
    timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += 2;
    pthread_mutex_lock(&readMutex);
    while (!readHeld && pthread_cond_timedwait(&readChanged, &readMutex, &end) == 0) {}
    const bool held = readHeld;
    pthread_mutex_unlock(&readMutex);
    return held;
}

Media::PreviewState waitForPreview(InprocMedia &media, int index, MediaImage *im) {
    const long end = nowMs() + 2000;
    Media::PreviewState state;
    do {
        state = media.preview(index, 192, 144, true, im);
        if (state != Media::PREVIEW_LOADING) break;
        usleep(1000);
    } while (nowMs() < end);
    return state;
}

void exerciseLoader(const char *root) {
    InprocMedia media(root, 0);
    check("indexes all three JPEGs", media.count() == 3);
    MediaImage im = {};
    check("decodes the rotated embedded thumbnail", media.load(0, 192, 144, true, &im) &&
          im.w == 8 && im.h == 16 && im.px[0] == 128 && im.px[3] == 255);
    media.release(&im);
    MediaEntry e = {};
    check("reads SOF, capture date and Sony panorama from sampled windows",
          media.describe(0, &e) && e.w == 16 && e.h == 8 && e.year == 2026 && e.mon == 12 &&
          e.day == 25 && e.hour == 12 && e.min == 34 && e.sec == 56 && e.panorama);
    check("skips the bulk of the 41 KiB APP1 segment", readBytes < 3 * ImageHeader::PAGE);

    pthread_mutex_lock(&readMutex);
    holdNextRead = true;
    pthread_mutex_unlock(&readMutex);
    check("starts a background load", media.preview(0, 192, 144, true, &im) == Media::PREVIEW_LOADING);
    check("can replace the request while the worker is inside pread", waitForRead() &&
          media.preview(1, 192, 144, true, &im) == Media::PREVIEW_LOADING &&
          media.preview(2, 192, 144, true, &im) == Media::PREVIEW_LOADING);
    pthread_mutex_lock(&readMutex);
    holdNextRead = false;
    pthread_cond_signal(&readChanged);
    pthread_mutex_unlock(&readMutex);

    check("returns only the newest requested image",
          waitForPreview(media, 2, &im) == Media::PREVIEW_READY && im.w == 24 && im.h == 8);
    media.release(&im);
    check("reuses the same worker for a subsequent thumbnail",
          waitForPreview(media, 1, &im) == Media::PREVIEW_READY && im.w == 8 && started == 1 && joined == 0);
    media.release(&im);
    media.cancelPreview(true);
    check("joins the gallery worker on drain", joined == 1);
    check("can recreate the worker when playback resumes",
          waitForPreview(media, 0, &im) == Media::PREVIEW_READY && im.h == 16 && started == 2);
    media.release(&im);
}

bool stopping() { return terminalStop.load(); }

void exerciseTerminalStop(const char *root) {
    InprocMedia media(root, 0);
    MediaImage im = {};
    a5kinproc::setPlaybackStopPredicate(stopping);
    const int joinedBefore = joined;
    pthread_mutex_lock(&readMutex);
    const unsigned readsBefore = readCalls;
    readHeld = false;
    holdNextRead = true;
    pthread_mutex_unlock(&readMutex);
    const bool active = media.preview(0, 192, 144, true, &im) == Media::PREVIEW_LOADING && waitForRead();
    terminalStop.store(true);
    check("terminal shutdown refuses a new preview during an active read",
          active && media.preview(1, 192, 144, true, &im) == Media::PREVIEW_MISSING);
    pthread_mutex_lock(&readMutex);
    holdNextRead = false;
    pthread_cond_signal(&readChanged);
    pthread_mutex_unlock(&readMutex);
    media.cancelPreview(true);
    check("terminal shutdown drains the held read without another card read",
          active && readCalls == readsBefore + 1 && joined == joinedBefore + 1 && im.px == 0);
    a5kinproc::setPlaybackStopPredicate(0);
    terminalStop.store(false);
}

} // namespace

int main() {
    char root[] = "/tmp/a5k-gallery-loader-XXXXXX";
    if (!mkdtemp(root)) return 1;
    char folder[80];
    snprintf(folder, sizeof folder, "%s/100MSDCF", root);
    char paths[3][100];
    bool made = mkdir(folder, 0700) == 0;
    for (int i = 0; i < 3; ++i) {
        snprintf(paths[i], sizeof paths[i], "%s/DSC%05d.JPG", folder, i + 1);
        const Bytes image = i == 0 ? withExif(16, 8) : grayJpeg(i == 1 ? 8 : 24);
        made &= writeImage(paths[i], image);
    }
    if (made) {
        exerciseLoader(root);
        check("destruction joins the restarted worker", joined == 2);
        exerciseTerminalStop(root);
    }
    for (int i = 0; i < 3; ++i) unlink(paths[i]);
    rmdir(folder);
    rmdir(root);
    return !made || failures != 0;
}
