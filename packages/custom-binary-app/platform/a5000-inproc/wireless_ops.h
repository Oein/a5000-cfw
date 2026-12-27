// Stock wireless settings behind our own screen (docs/RE/menu/0020).
#pragma once
#include "uicore/wireless.h"

namespace a5kinproc {
class Engine;
uicore::Wireless *wirelessOps(Engine *eng);
}
