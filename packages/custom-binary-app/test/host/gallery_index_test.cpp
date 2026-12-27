// Compile this test with avchd_thumb.cpp and nanojpeg.c, using -Iuicore/include -pthread.
// The test builds its own catalog. Pass --bench to time the in-memory index stages.
#include "../../platform/a5000-inproc/playback_inproc.cpp"

#include <assert.h>
#include <string>
#include <vector>

namespace uicore {
void beat() {}
void logf(const char *, ...) {}
}

// The camera's file and movie models are not part of this test.
namespace a5kinproc {
bool editBegin(Engine *, int, const int *, int, PbSource *) { return false; }
void editStatus(Engine *, uicore::MediaJob *) {}
void editEnd(Engine *) {}
bool movieOpen(Engine *, const PbFile &) { return false; }
void movieStatus(Engine *, uicore::MovieStatus *) {}
void movieCommand(Engine *, int) {}
void movieClose(Engine *) {}
void playbackClosed(Engine *) {}
int playbackPref(Engine *, int) { return -1; }
void setPlaybackPref(Engine *, int, int) {}
}

namespace {

struct Batch {
    size_t first, nameOffset;
};

struct Card {
    std::vector<Entry> entries;
    std::vector<Batch> batches;
    std::string folder;
    int folderNo;

    void start(const char *path, int no) {
        folder = path;
        folderNo = no;
        Batch b = {entries.size(), folder.size() + 1};
        batches.push_back(b);
    }

    void add(const char *name, int fileNo, bool raw, bool movie, int time) {
        Entry e = {};
        int n = snprintf(e.path, sizeof e.path, "%s/%s", folder.c_str(), name);
        assert(n > 0 && n < (int)sizeof e.path);
        snprintf(e.name, sizeof e.name, "%.15s", name);
        snprintf(e.folder, sizeof e.folder, "%s", strrchr(folder.c_str(), '/') + 1);
        e.stemLength = strrchr(name, '.') - name;
        e.folderNo = folderNo;
        e.fileNo = fileNo;
        e.raw = raw;
        e.movie = movie;
        e.w = entries.size();  // Unique fake identity, even for repeated filenames.
        e.h = time;
        entries.push_back(e);
    }
};

struct ReadMtime {
    std::vector<int> *statCalls;

    long operator()(Entry &entry) const {
        if (!entry.mtime) {
            if (statCalls) statCalls->push_back(entry.w);
            entry.mtime = entry.h;
        }
        return entry.mtime;
    }
};

static void indexCard(const Card &card, Entry *entries, int &count, uint16_t *order, ReadMtime readTime) {
    for (size_t i = 0; i < card.batches.size(); ++i) {
        Batch b = card.batches[i];
        size_t end = i + 1 == card.batches.size() ? count : card.batches[i + 1].first;
        a5kinproc::hidePairedRaw(entries + b.first, end - b.first, b.nameOffset, order, uicore::beat);
    }
    a5kinproc::orderGallery(entries, count, order, readTime, uicore::beat);
}

static void legacyStem(const char *name, char *out, size_t capacity) {
    const char *dot = strrchr(name, '.');
    size_t len = dot ? (size_t)(dot - name) : strlen(name);
    size_t i = 0;
    for (; i < len && i + 1 < capacity; ++i) out[i] = tolower((unsigned char)name[i]);
    out[i] = 0;
}

static long legacyKey(const Entry &entry) {
    return (entry.movie ? 1000000000L : 0) + (long)entry.folderNo * 100000 + entry.fileNo;
}

// Prior quadratic index passes. The differential oracle can use full names
// and exact directories for cases where the old displayed-name match was wrong.
static void legacyIndex(Entry *entries, int &count, ReadMtime readTime, bool exact) {
    for (int i = 0; i < count; ++i) {
        Entry &raw = entries[i];
        if (!raw.raw || raw.dead) continue;
        if ((i & 63) == 63) uicore::beat();
        const char *rawBase = exact ? strrchr(raw.path, '/') + 1 : raw.name;
        char stem[256];
        legacyStem(rawBase, stem, sizeof stem);
        for (int j = 0; j < count; ++j) {
            const Entry &still = entries[j];
            if (j == i || still.raw || still.movie || still.folderNo != raw.folderNo) continue;
            const char *base = exact ? strrchr(still.path, '/') + 1 : still.name;
            if (exact && (base - still.path != rawBase - raw.path ||
                          memcmp(still.path, raw.path, base - still.path))) continue;
            char candidate[256];
            legacyStem(base, candidate, sizeof candidate);
            if (!strcmp(stem, candidate)) {
                raw.dead = true;
                break;
            }
        }
    }
    int live = 0;
    for (int i = 0; i < count; ++i)
        if (!entries[i].dead) entries[live++] = entries[i];
    count = live;

    for (int i = 1; i < count; ++i) {
        if ((i & 63) == 63) uicore::beat();
        Entry entry = entries[i];
        long key = legacyKey(entry);
        int j = i - 1;
        while (j >= 0 && legacyKey(entries[j]) > key) {
            entries[j + 1] = entries[j];
            --j;
        }
        entries[j + 1] = entry;
    }

    for (int i = 0; i < count; ++i) {
        if (!entries[i].movie) continue;
        Entry movie = entries[i];
        long t = readTime(movie);
        int lo = 0, hi = i;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (readTime(entries[mid]) <= t) lo = mid + 1;
            else hi = mid;
        }
        memmove(entries + lo + 1, entries + lo, (i - lo) * sizeof movie);
        entries[lo] = movie;
        uicore::beat();
    }
}

static void compare(const Card &card, bool exact) {
    if (card.entries.empty()) return;
    int baselineCount = card.entries.size(), count = baselineCount;
    std::vector<Entry> baseline = card.entries, indexed = card.entries;
    std::vector<int> oldStats, newStats;
    std::vector<uint16_t> order(count);
    ReadMtime oldTime = {&oldStats}, newTime = {&newStats};
    legacyIndex(&baseline[0], baselineCount, oldTime, exact);
    indexCard(card, &indexed[0], count, &order[0], newTime);
    assert(count == baselineCount && newStats == oldStats);
    for (int i = 0; i < count; ++i) {
        assert(indexed[i].w == baseline[i].w);
        assert(indexed[i].mtime == baseline[i].mtime);
        assert(!strcmp(indexed[i].path, baseline[i].path));
    }
}

static unsigned randomState = 0x0f31a506;

static unsigned nextRandom() {
    randomState ^= randomState << 13;
    randomState ^= randomState >> 17;
    return randomState ^= randomState << 5;
}

static void randomCases() {
    for (int sample = 0; sample < 600; ++sample) {
        Card card;
        int dirs = 1 + nextRandom() % 8;
        for (int d = 0; d < dirs; ++d) {
            int no = 100 + nextRandom() % 4;
            char path[64];
            snprintf(path, sizeof path, "/DCIM/%03dFolder-%d", no, d);
            card.start(path, no);
            int files = nextRandom() % 97;
            for (int i = 0; i < files; ++i) {
                unsigned kind = nextRandom() % 7;
                int number = nextRandom() % 15;
                const char *ext[] = {"JPG", "jpeg", "ARW", "arw", "MP4", "mTs", "MoV"};
                const char *stem = (i & 1) ? "DSC" : "dsc";
                if (nextRandom() % 4 == 0) stem = "File.with.several.dots-";
                char name[64];
                snprintf(name, sizeof name, "%s%05d.%s", stem, number, ext[kind]);
                card.add(name, number, kind == 2 || kind == 3, kind >= 4, (int)(nextRandom() % 13) - 3);
                if (nextRandom() % 11 == 0) card.entries.back().mtime = 1;
            }
        }
        compare(card, true);
    }
}

struct TempCard {
    std::string root;
    std::vector<std::string> files, directories;

    TempCard() {
        char name[] = "/tmp/a5k-gallery-test.XXXXXX";
        char *dir = mkdtemp(name);
        assert(dir);
        root = dir;
    }
    ~TempCard() {
        for (size_t i = 0; i < files.size(); ++i) assert(unlink(files[i].c_str()) == 0);
        for (size_t i = directories.size(); i; --i) assert(rmdir(directories[i - 1].c_str()) == 0);
        assert(rmdir(root.c_str()) == 0);
    }
    void mkdirAt(const char *rel) {
        std::string path = root + rel;
        assert(mkdir(path.c_str(), 0700) == 0);
        directories.push_back(path);
    }
    void file(const std::string &rel, long time) {
        std::string path = root + rel;
        int fd = open(path.c_str(), O_CREAT | O_WRONLY | O_EXCL, 0600);
        assert(fd >= 0 && write(fd, "x", 1) == 1 && close(fd) == 0);
        struct timespec times[2] = {{time, 0}, {time, 0}};
        assert(utimensat(AT_FDCWD, path.c_str(), times, 0) == 0);
        files.push_back(path);
    }
};

static void filesystemIndex() {
    TempCard card;
    card.mkdirAt("/DCIM");
    card.mkdirAt("/DCIM/100FIRST");
    card.mkdirAt("/DCIM/100SECOND");
    card.mkdirAt("/MP_ROOT");
    card.mkdirAt("/MP_ROOT/100ANV01");
    card.mkdirAt("/PRIVATE");
    card.mkdirAt("/PRIVATE/AVCHD");
    card.mkdirAt("/PRIVATE/AVCHD/BDMV");
    card.mkdirAt("/PRIVATE/AVCHD/BDMV/STREAM");
    card.file("/DCIM/100FIRST/DSC00001.jpg", 110);
    card.file("/DCIM/100FIRST/dsc00001.JPEG", 110);
    card.file("/DCIM/100FIRST/Dsc00001.ArW", 110);
    card.file("/DCIM/100FIRST/dsc00001.arw", 110);
    card.file("/DCIM/100SECOND/Dsc00001.ArW", 110);
    card.file("/DCIM/100FIRST/odd.long.stem_A2.ARW", 125);
    card.file("/DCIM/100FIRST/odd.long.stem_B2.JPG", 125);
    card.file("/DCIM/100FIRST/another.long.stem_C3.ArW", 140);
    card.file("/DCIM/100FIRST/Another.Long.Stem_c3.JpEg", 140);
    card.file("/DCIM/100FIRST/.hidden.JPG", 135);
    card.file("/DCIM/100FIRST/ignore.THM", 135);
    card.file("/MP_ROOT/100ANV01/MAH00001.mP4", 115);
    card.file("/PRIVATE/AVCHD/BDMV/STREAM/00000.MtS", 90);

    const std::string folder = "/DCIM/100FIRST/";
    const std::string maxPath = folder + std::string(255 - card.root.size() - folder.size() - 6, 'x') + "05.JPG";
    card.file(maxPath, 150);
    card.file(maxPath + ".ARW", 151);  // Shares all bytes of the representable path.

    InprocMedia *media = new InprocMedia((card.root + "/DCIM").c_str(), 0);
    assert(media->count() == 9);
    int raw = 0, movie = 0, maxPathCount = 0;
    for (int i = 0; i < media->count(); ++i) {
        MediaEntry item;
        assert(media->describe(i, &item));
        assert(item.size == 0 && item.w == 0);  // No metadata load during enumeration.
        if (item.raw) {
            ++raw;
            assert((!strcmp(item.folder, "100SECOND") && item.fileNo == 1) ||
                   (!strcmp(item.folder, "100FIRST") && item.fileNo == 2));
        }
        if (item.movie) {
            ++movie;
            if (item.fileNo == 0) assert(i == 0 && !strcmp(item.name, "00000.MtS"));
            if (item.fileNo == 1) {
                int group = 0, clip = 0;
                assert(!strcmp(item.name, "MAH00001.mP4"));
                assert(media->stockPosition(i, 1, &group, &clip) && group == 1 && clip == 1);
            }
        }
        if (item.fileNo == 5) {
            ++maxPathCount;
            assert(!item.raw && media->info(i, &item) && item.size == 1);
        }
    }
    assert(raw == 2 && movie == 2 && maxPathCount == 1);
    media->refresh();
    assert(media->count() == 9);
    delete media;

    media = new InprocMedia((card.root + "/missing/DCIM").c_str(), 0);
    assert(media->count() == 0);
    delete media;
}

static void capacity() {
    TempCard card;
    card.mkdirAt("/DCIM");
    card.mkdirAt("/DCIM/100MSDCF");
    card.mkdirAt("/MP_ROOT");
    card.mkdirAt("/MP_ROOT/100ANV01");
    for (int i = 1; i <= kMaxEntries / 2; ++i) {
        char path[64];
        snprintf(path, sizeof path, "/DCIM/100MSDCF/DSC%05d.JPG", i);
        card.file(path, i);
        memcpy(path + strlen(path) - 3, "ARW", 3);
        card.file(path, i);
    }
    card.file("/MP_ROOT/100ANV01/MAH00001.MP4", 5000);
    InprocMedia *media = new InprocMedia((card.root + "/DCIM").c_str(), 0);
    assert(media->count() == kMaxEntries / 2);
    for (int i = 0; i < media->count(); ++i) {
        MediaEntry item;
        assert(media->describe(i, &item));
        assert(!item.raw && !item.movie && item.fileNo == i + 1);
    }
    delete media;

    media = new InprocMedia((card.root + "/NO_DCIM").c_str(), 0);
    MediaEntry item;
    assert(media->count() == 1 && media->describe(0, &item) && item.movie);
    delete media;
}

static Card benchmarkCard(unsigned size, bool mixed, bool moviesOnly) {
    Card card;
    card.start("/DCIM/100MSDCF", 100);
    for (unsigned i = 0; i < size; ++i) {
        unsigned file = mixed ? (i * 3637) % size / 2 : i + 1;
        bool movie = moviesOnly || (mixed && i % 20 == 0);
        bool raw = mixed && !movie && ((i * 3637) % size) % 2;
        char name[16];
        snprintf(name, sizeof name, "DSC%05u.%s", file, movie ? "MP4" : raw ? "ARW" : "JPG");
        card.add(name, file, raw, movie, moviesOnly ? size - i : file * 4 + i % 3);
    }
    return card;
}

static double microseconds() {
    struct timespec t;
    assert(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static double measure(const Card &card, std::vector<Entry> &arena, std::vector<uint16_t> &order,
                      int iterations, bool baseline) {
    double elapsed = 0;
    int initial = card.entries.size();
    ReadMtime read = {0};
    for (int i = 0; i < iterations; ++i) {
        memcpy(&arena[0], &card.entries[0], initial * sizeof(Entry));
        int count = initial;
        double t = microseconds();
        if (baseline) legacyIndex(&arena[0], count, read, false);
        else indexCard(card, &arena[0], count, &order[0], read);
        elapsed += microseconds() - t;
    }
    return elapsed / iterations;
}

static void benchmark(const char *label, const Card &card, int iterations) {
    compare(card, false);
    std::vector<Entry> arena(card.entries.size());
    std::vector<uint16_t> order(card.entries.size());
    std::vector<double> old, now;
    for (int sample = 0; sample < 9; ++sample) {
        if (sample % 2 == 0) {
            old.push_back(measure(card, arena, order, iterations, true));
            now.push_back(measure(card, arena, order, iterations, false));
        } else {
            now.push_back(measure(card, arena, order, iterations, false));
            old.push_back(measure(card, arena, order, iterations, true));
        }
    }
    std::sort(old.begin(), old.end());
    std::sort(now.begin(), now.end());
    printf("%s (%zu entries, 9 x %d): %.3f -> %.3f us, %.2fx\n", label, card.entries.size(),
           iterations, old[4], now[4], old[4] / now[4]);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--bench")) {
        printf("Entry: %zu bytes, index scratch at capacity: %zu bytes\n", sizeof(Entry), kMaxEntries * sizeof(uint16_t));
        benchmark("Small ordered JPEG", benchmarkCard(8, false, false), 10000);
        benchmark("Small mixed", benchmarkCard(24, true, false), 10000);
        benchmark("Shuffled mixed", benchmarkCard(kMaxEntries, true, false), 1);
        benchmark("Reverse movie timestamps", benchmarkCard(kMaxEntries, false, true), 1);
        return 0;
    }
    randomCases();
    filesystemIndex();
    capacity();
    puts("600 randomized cases, mixed filesystem, cap and movie-only checks passed");
}
