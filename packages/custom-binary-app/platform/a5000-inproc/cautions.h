// Stock views that open by themselves (docs/RE/display/0018): they run behind our picture, we show our own.
#pragma once
#include "uicore/platform.h"

namespace a5kinproc {
class Engine;

// Worker thread, from the funcMode gate. True = a stock view of this kind is on top and stays behind our picture:
// the gate must not give the screen to stock.
bool coverTick(Engine *eng, int funcMode, long now);

// A stock view came up that neither we nor the user opened (playback after a USB session, the menu after a MENU
// key before our UI ran): stay in front and send stock back to shooting. A view that
// works on the card or does not close stays behind our notice and gets the keys. False = no such view.
bool coverStray(Engine *eng, int funcMode, bool stray, long now);

// Key hook, any thread, plain reads: what the stock view behind our picture needs from a press. A message closes
// on the center button whatever was pressed; a question gets the key itself.
enum CoverKey { COVER_NONE, COVER_ANY_BUTTON, COVER_STOCK };
CoverKey coverKey();

// clock_start.cpp: the first clock setup. askClock() = the camera waits for one, our screen asks for it.
void askClock();
bool clockAsked();
bool setFirstClock(Engine *eng, const uicore::ClockValue *v);   // 0 = keep the default date

// early_hold.cpp: our (still empty) picture and key hook before our UI runs. End gives back what the UI did not take.
uicore::Display *takeHeldDisplay();
void earlyHoldEnd();
bool holdKeys(unsigned long libObj);    // input_createevent.cpp
bool keysHeld();
void releaseHeldKeys();
bool coverShown();                      // our screen shows the message already

// What our screen shows now. False = nothing.
bool coverNotice(uicore::Notice *out);

// display_rigel.cpp: take the panel from a stock view we had given it to, and give it back afterwards.
bool coverTakePanel();
void coverReturnPanel(bool had);

// The camera's own offer to repair the image database is on top: our repair screen goes on with it. below = the view under it.
bool adoptRepairView(Engine *eng, int *below);
// Auto Review runs in playback mode 21 but inside the stock shooting view.
bool autoReviewUp(Engine *eng, int funcMode);
}
