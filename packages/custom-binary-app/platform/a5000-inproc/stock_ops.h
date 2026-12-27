// Stock functions driven from our own screen (docs/RE/menu/0018). The stock view, when the function needs its
// model tree, is opened behind our picture and never gets a key; we send its model commands ourselves.
#pragma once
#include "uicore/platform.h"

namespace a5kinproc {
class Engine;

bool opBegin(Engine *eng, int op);                 // false = not one of ours / cannot start now
void opStatus(Engine *eng, uicore::OpStatus *out);
void opAnswer(Engine *eng, bool yes);
void opStep(Engine *eng, int dir);
void opEnd(Engine *eng);

// A stock view is up behind our picture: the funcMode gate must not hand the screen over (display_rigel.cpp).
enum { HOSTED_NOT_SHOOTING = 2 };                  // the camera left the shooting mode for it
extern volatile int g_hostedView;
extern volatile int g_powerOff;

// Startup repair of the image database: engine_host asks, our screen answers (a5k_ui_media_repair_v1).
int  takeOpRequest();
void requestOp(int op);
}
