// The time between the start of the stock shooting view and our own screen. The host opens that view before our
// UI runs, so the user would see the stock screen, and a MENU key would open the stock menu. Our display takes the
// panel first, with an empty picture over the live view, and the menu keys are dropped until the UI runs; the
// shutter and the movie button work as always. If the UI does not come up, stock gets its screen and keys back.
#include "cautions.h"
#include "engine.h"
#include <pthread.h>
#include <stdio.h>
#include <time.h>

namespace a5kinproc {
uicore::Display *createVdfDisplay(Engine *eng);

namespace {
enum { HOLD_MAX_S = 60 };
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
uicore::Display *g_display;

void *guard(void *) {
    for (int s = 0; s < HOLD_MAX_S && keysHeld(); ++s) {
        struct timespec t = { 1, 0 };
        nanosleep(&t, 0);
    }
    earlyHoldEnd();
    return 0;
}
} // namespace

uicore::Display *takeHeldDisplay() {
    pthread_mutex_lock(&g_lock);
    uicore::Display *d = g_display;
    g_display = 0;
    pthread_mutex_unlock(&g_lock);
    return d;
}

void earlyHoldEnd() {
    releaseHeldKeys();
    if (uicore::Display *d = takeHeldDisplay()) {
        d->shutdown();
        delete d;
    }
}
} // namespace a5kinproc

// Called by the host right before it opens the stock shooting view.
extern "C" __attribute__((visibility("default")))
int a5k_ui_hold_v1(void) {
    using namespace a5kinproc;
    static Engine eng;
    static bool called;
    if (called || !eng.resolve()) return -1;
    called = true;
    const bool keys = holdKeys(eng.libObj());
    uicore::Display *d = createVdfDisplay(&eng);
    if (d && !d->init()) { delete d; d = 0; }
    g_display = d;
    pthread_t t;
    if (pthread_create(&t, 0, guard, 0)) { earlyHoldEnd(); return -1; }
    pthread_detach(t);
    fprintf(stderr, "  [ui] before the UI: panel %s, menu keys %s\n", d ? "ours" : "stock", keys ? "dropped" : "stock");
    return 0;
}
