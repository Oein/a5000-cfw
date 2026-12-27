// cd uicore && make TARGET=host && g++ -std=c++11 -O1 -fno-rtti -fno-exceptions -Iinclude \
//   ../test/host/gallery_edit_test.cpp build/host/libuicore.a -o /tmp/gallery_edit && /tmp/gallery_edit
// Tasks of the gallery (docs/RE/playback/0014): which files a job gets, that nothing is changed without the
// confirmation, that protected files are not deleted, and that a job cannot be left while it runs.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/platform.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using namespace uicore;

static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t += 10; } };

struct Job { int edit; std::vector<int> items; };
struct TestMedia : Media {
    struct File { int day; bool prot, print; };
    std::vector<File> file;                 // oldest first
    std::vector<Job> jobs;
    int polls, ended;
    bool hold;                              // the running job does not finish
    TestMedia() : polls(0), ended(0), hold(false) {
        for (int i = 0; i < 6; ++i) { File f = { i < 2 ? 1 : 2, i == 4, false }; file.push_back(f); }
    }
    int count() { return (int)file.size(); }
    bool info(int i, MediaEntry *e) {
        if (i < 0 || i >= count()) return false;
        memset(e, 0, sizeof *e);
        e->folderNo = 100; e->fileNo = i + 1; e->w = 1920; e->h = 1080;
        e->year = 2026; e->mon = 1; e->day = file[i].day;
        e->prot = file[i].prot; e->print = file[i].print;
        snprintf(e->name, sizeof e->name, "DSC%05d.JPG", i + 1);
        snprintf(e->folder, sizeof e->folder, "100MSDCF");
        return true;
    }
    bool load(int, int, int, bool, MediaImage *out) {
        out->w = out->h = 8;
        out->px = (u8 *)calloc(8 * 8, 4);
        return true;
    }
    void release(MediaImage *im) { free(im->px); im->px = 0; }
    void refresh() {}
    bool canEdit() const { return true; }
    bool editBegin(int edit, const int *items, int n) {
        Job j; j.edit = edit; j.items.assign(items, items + n);
        jobs.push_back(j); polls = 0;
        return true;
    }
    void editStatus(MediaJob *out) {
        out->total = (int)jobs.back().items.size(); out->failed = 0;
        const bool done = !hold && ++polls > 2;
        out->state = done ? MediaJob::DONE : MediaJob::RUN;
        out->done = done ? out->total : 0;
    }
    void editEnd() {
        ended++;
        const Job &j = jobs.back();
        for (int k = (int)j.items.size() - 1; k >= 0; --k) {
            const int i = j.items[k];
            if (j.edit == EDIT_DELETE) file.erase(file.begin() + i);
            else if (j.edit == EDIT_PROTECT || j.edit == EDIT_UNPROTECT) file[i].prot = j.edit == EDIT_PROTECT;
            else file[i].print = j.edit == EDIT_PRINT;
        }
    }
    int pref(int which) { return which == PREF_VIEW_MODE ? 3 : -1; }
};

struct Bench {
    TestMedia media; TestClock clock; App app; Canvas canvas; Screen *screen;
    Bench(int task) {
        Platform p = Platform();
        p.media = &media; p.clock = &clock;
        app.init(Options(), p);
        screen = createPlaybackScreen(task);
        app.pushScreen(screen);
        run(4);
    }
    void run(int frames) {
        while (frames-- && open()) { screen->update(app); if (open()) screen->draw(canvas, app); }
    }
    void key(Action a) { if (open()) screen->onAction(a, 1, app); run(3); }
    bool open() { return !strcmp(app.topTitle(), "playback"); }
};
static bool same(const Job &j, int edit, int a, int b = -1, int c = -1) {
    std::vector<int> want;
    if (a >= 0) want.push_back(a);
    if (b >= 0) want.push_back(b);
    if (c >= 0) want.push_back(c);
    return j.edit == edit && j.items == want;
}

int main() {
    {   // The newest file is shown first: positions 0, 1, 2 are items 5, 4 (protected), 3.
        Bench b(GALLERY_DELETE);
        b.key(ACT_MENU);
        check("an empty selection starts nothing", b.media.jobs.empty());
        b.key(ACT_CONFIRM); b.key(ACT_NAV_RIGHT); b.key(ACT_CONFIRM); b.key(ACT_NAV_RIGHT); b.key(ACT_CONFIRM);
        b.key(ACT_MENU);
        check("the confirmation comes before the job", b.media.jobs.empty());
        b.key(ACT_CONFIRM);
        check("the confirmation starts on Cancel", b.media.jobs.empty() && b.open());
        b.media.hold = true;
        b.key(ACT_MENU); b.key(ACT_NAV_LEFT); b.key(ACT_CONFIRM);
        check("delete gets the ticked files without the protected one", b.media.jobs.size() == 1 && same(b.media.jobs[0], EDIT_DELETE, 3, 5));
        b.key(ACT_MENU); b.key(ACT_BACK); b.key(ACT_PLAYBACK);
        check("a running job keeps the screen", b.open() && !b.media.ended);
        b.media.hold = false; b.run(8);
        check("the job ends once and the files are gone", b.media.ended == 1 && b.media.count() == 4 && b.open());
    }
    {   // One tick on a protected file and one on an ordinary file: two jobs, split before the first one runs.
        Bench b(GALLERY_PROTECT);
        b.key(ACT_CONFIRM); b.key(ACT_NAV_RIGHT); b.key(ACT_CONFIRM); b.key(ACT_MENU); b.key(ACT_CONFIRM); b.run(16);
        check("ticks protect one file and release the other", b.media.jobs.size() == 2 &&
              same(b.media.jobs[0], EDIT_PROTECT, 5) && same(b.media.jobs[1], EDIT_UNPROTECT, 4) &&
              b.media.file[5].prot && !b.media.file[4].prot);
    }
    {   // Whole date: the four files of day 2, less the protected one.
        Bench b(GALLERY_DELETE_SET);
        b.key(ACT_CONFIRM); b.run(8); b.key(ACT_NAV_LEFT); b.key(ACT_CONFIRM); b.run(12);
        check("a whole date leaves other dates and protected files", b.media.jobs.size() == 1 &&
              same(b.media.jobs[0], EDIT_DELETE, 2, 3, 5) && b.media.count() == 3);
    }
    {
        Bench b(GALLERY_PRINT_CLEAR);
        check("no print mark, no job", b.media.jobs.empty());
        Bench c(GALLERY_PRINT);
        c.key(ACT_CONFIRM); c.key(ACT_MENU); c.key(ACT_CONFIRM); c.run(8);
        check("print marks the ticked file", c.media.jobs.size() == 1 && same(c.media.jobs[0], EDIT_PRINT, 5) && c.media.file[5].print);
    }
    printf(failures ? "FAIL %d\n" : "ALL PASS\n", failures);
    return failures != 0;
}
