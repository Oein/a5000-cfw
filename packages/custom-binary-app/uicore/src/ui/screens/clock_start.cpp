// First clock setup after Initialize or a lost clock (docs/RE/display/0018): the area screen, the date screen, then
// the notice that ends the stock wizard. If nothing was stored, the camera keeps its default date.
#include "uicore/screen.h"
#include "uicore/app.h"
#include <string.h>

namespace uicore {

void clockStartService(App &app) {
    enum { IDLE, AREA, DATE };
    static int step = IDLE;
    if (!app.camera() || strcmp(app.topTitle(), "SHOOTING")) return;
    if (step == IDLE) {
        if (!app.camera()->clockStartAsked()) return;
        step = AREA;
        if (Screen *s = createEditorScreen(app, 144)) app.pushScreen(s);
    } else if (step == AREA) {
        step = DATE;
        if (Screen *s = createEditorScreen(app, 143)) app.pushScreen(s);
    } else {
        step = IDLE;
        app.camera()->clockStartEnd();
        app.pushScreen(createComputerAppNotice());
    }
}

} // namespace uicore
