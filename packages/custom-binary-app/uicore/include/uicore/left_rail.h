#pragma once
#include "uicore/action.h"

namespace uicore {

class Canvas;
class Gfx;

// Labels are borrowed and consumed before the callback is called for the next row.
struct LeftRailRow {
    const char *label;
    int icon;                    // -1 when the row has no icon
    bool enabled, current, visible;
    bool danger;                 // optional warning tone for a visible action
};

struct LeftRailColumn {
    const char *heading;
    int width;                   // 0 uses the default share of the available width
    int count, selected;
    bool enabled;
};

struct LeftRail {
    const char *title, *footer, *status;
    LeftRailColumn columns[2];
    int columnCount, activeColumn;
    bool skipDisabled;
    int maxWidth;                // 0 uses the default cap for one or two columns
    LeftRailRow (*rowAt)(const void *context, int column, int row);
    const void *context;
};

enum LeftRailHorizontal {
    LEFT_RAIL_UP_DOWN,
    LEFT_RAIL_STEP_HORIZONTAL,
    LEFT_RAIL_BACK_ON_LEFT
};

enum LeftRailResult {
    LEFT_RAIL_IGNORED,
    LEFT_RAIL_MOVED,
    LEFT_RAIL_CONFIRM,
    LEFT_RAIL_CANCEL,
    LEFT_RAIL_UNAVAILABLE
};

void drawLeftRail(Canvas &canvas, const Gfx &gfx, const LeftRail &rail);
LeftRailResult handleLeftRail(Action action, LeftRail &rail,
                              LeftRailHorizontal horizontal = LEFT_RAIL_UP_DOWN);

} // namespace uicore
