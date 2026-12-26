#include "uicore/left_rail.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include <algorithm>
#include <string.h>

namespace uicore {
namespace {

enum { LEFT = 12, TOP = 20, BOTTOM = 460, PAD = 10, GAP = 8, ROW_MIN = 44, ROW_MAX = 72 };
const Color kPanel = { 19, 25, 31, 255 };
const Color kTile = { 35, 43, 52, 255 };
const Color kBorder = { 74, 87, 98, 255 };
const Color kAmber = { 255, 188, 74, 255 };
const Color kSelected = { 72, 53, 29, 255 };
const Color kInactiveSelection = { 50, 61, 74, 255 };
const Color kText = { 245, 247, 249, 255 };
const Color kDim = { 132, 140, 150, 255 };
const Color kDanger = { 255, 139, 131, 255 };

bool valid(const LeftRail &rail) {
    return rail.rowAt && rail.columnCount >= 1 && rail.columnCount <= 2;
}

void fittedText(Canvas &c, const Gfx &g, int font, int x, int y, int width,
                const char *label, Color color) {
    if (!label || width <= 0) return;
    if (g.textWidth(font, label) <= width) {
        g.text(c, font, x, y, label, color, false);
        return;
    }
    if (g.textWidth(font, "...") > width) return;
    char buffer[128];
    size_t length = std::min(strlen(label), sizeof buffer - 4);
    while (length > 0 && (static_cast<unsigned char>(label[length]) & 0xc0) == 0x80) --length;
    memcpy(buffer, label, length);
    for (;;) {
        memcpy(buffer + length, "...", 4);
        if (g.textWidth(font, buffer) <= width) {
            g.text(c, font, x, y, buffer, color, false);
            return;
        }
        if (!length) return;
        do { --length; } while (length && (static_cast<unsigned char>(buffer[length]) & 0xc0) == 0x80);
    }
}

void drawSelectedLabel(Canvas &c, const Gfx &g, int width, const char *label) {
    if (!label || !*label) return;
    const int font = GF_UI_19;
    if (g.textWidth(font, label) <= width) {
        g.text(c, font, LEFT + PAD, BOTTOM - 66, label, kText, false);
        return;
    }
    char line[128];
    size_t length = std::min(strlen(label), sizeof line - 1);
    memcpy(line, label, length);
    for (; length > 0; --length) {
        if ((static_cast<unsigned char>(label[length]) & 0xc0) == 0x80) continue;
        line[length] = 0;
        if (g.textWidth(font, line) <= width) break;
    }
    if (!length) return;
    while (length > 0 && label[length] != ' ') --length;
    if (length) line[length] = 0;
    else length = strlen(line);
    g.text(c, font, LEFT + PAD, BOTTOM - 82, line, kText, false);
    while (label[length] == ' ') ++length;
    fittedText(c, g, font, LEFT + PAD, BOTTOM - 64, width, label + length, kText);
}

void drawScrollTriangle(Canvas &c, int center, int top, bool up) {
    for (int row = 0; row < 4; ++row) {
        const int half = up ? row : 3 - row;
        c.fillRect(center - half, top + row, 2 * half + 1, 1, kDim);
    }
}

bool drawColumn(Canvas &c, const Gfx &g, const LeftRail &rail, int index, int x, int width, int y) {
    const LeftRailColumn &column = rail.columns[index];
    const bool active = column.enabled && index == rail.activeColumn;
    if (column.heading) {
        fittedText(c, g, GF_UI_20, x + 4, y + 17, width - 8, column.heading, active ? kAmber : kDim);
        y += 26;
    }
    int rows = 0;
    int selectedRank = 0;
    int iconGutter = 0;
    for (int i = 0; i < column.count; ++i) {
        const LeftRailRow row = rail.rowAt(rail.context, index, i);
        if (!row.visible) continue;
        if (i == column.selected) selectedRank = rows;
        ++rows;
        int w = 0, h = 0;
        if (!iconGutter && row.icon >= 0 && g.iconSize(row.icon, &w, &h) && w > 0 && h > 0)
            iconGutter = std::min(44, width / 3);
    }
    const int rowRoom = BOTTOM - 94 - y;
    const int rowHeight = std::max<int>(ROW_MIN, std::min<int>(ROW_MAX, rowRoom / std::max(1, rows)));
    const int maxRows = rowRoom / rowHeight;
    const int start = std::min(std::max(0, selectedRank - maxRows / 2), std::max(0, rows - maxRows));
    if (start > 0)
        drawScrollTriangle(c, x + width / 2, y - 5, true);
    int visible = 0;
    int slot = 0;
    bool clipped = false;
    for (int i = 0; i < column.count && slot < maxRows; ++i) {
        const LeftRailRow row = rail.rowAt(rail.context, index, i);
        if (!row.visible || visible++ < start) continue;
        const int cy = y + slot++ * rowHeight;
        const bool selected = i == column.selected;
        const bool enabled = column.enabled && row.enabled;
        const Color text = !enabled ? kDim : row.danger ? kDanger : kText;
        const Color fill = !selected || !column.enabled ? kTile : active ? kSelected : kInactiveSelection;
        c.fillRect(x, cy, width, rowHeight - 3, fill);
        if (selected && active) c.rectOutline(x, cy, width, rowHeight - 3, enabled ? kAmber : kDim);
        else if (selected && column.enabled) c.rectOutline(x, cy, width, rowHeight - 3, kBorder);
        const int tx = x + 8 + iconGutter;
        int w = 0, h = 0;
        if (iconGutter && row.icon >= 0 && g.iconSize(row.icon, &w, &h) && h > 0) {
            const int scaledHeight = std::min(36, (iconGutter - 6) * h / std::max(1, w));
            if (scaledHeight > 0) {
                const int scaledWidth = std::max(1, w * scaledHeight / h);
                g.iconScaled(c, row.icon, x + 8 + (iconGutter - scaledWidth) / 2,
                             cy + (rowHeight - 3 - scaledHeight) / 2, scaledHeight, h, 0, 0,
                             enabled ? 255 : 108);
            }
        }
        const int right = x + width - (row.current ? 18 : 8);
        clipped |= selected && active && row.label && g.textWidth(GF_UI_20, row.label) > right - tx;
        fittedText(c, g, GF_UI_20, tx, cy + rowHeight / 2 + 5, right - tx, row.label, text);
        if (row.current)
            c.fillRect(x + width - 11, cy + rowHeight / 2 - 3, 5, 5, enabled ? kAmber : kDim);
    }
    if (start + maxRows < rows)
        drawScrollTriangle(c, x + width / 2, y + slot * rowHeight + 2, false);
    return clipped;
}

} // namespace

void drawLeftRail(Canvas &c, const Gfx &g, const LeftRail &rail) {
    if (!valid(rail)) return;
    const bool paired = rail.columnCount == 2;
    const int maximum = std::min(c.width() - 2 * LEFT, rail.maxWidth > 0 ? rail.maxWidth : paired ? 440 : 276);
    const int gap = paired ? GAP : 0;
    const int room = maximum - 2 * PAD - gap;
    if (room < 48 * rail.columnCount) return;
    const int share = room / rail.columnCount;
    int widths[2] = { rail.columns[0].width > 0 ? std::min(room, std::max(48, rail.columns[0].width)) : share,
                      paired ? (rail.columns[1].width > 0 ? std::min(room, std::max(48, rail.columns[1].width)) : share) : 0 };
    if (widths[0] + widths[1] > room) {
        if (paired) {
            widths[0] = std::max(48, std::min(room - 48, room * widths[0] / (widths[0] + widths[1])));
            widths[1] = room - widths[0];
        } else widths[0] = room;
    }
    const int panelWidth = widths[0] + widths[1] + gap + 2 * PAD;
    c.fillRect(LEFT, TOP, panelWidth, BOTTOM - TOP, kPanel);
    c.rectOutline(LEFT, TOP, panelWidth, BOTTOM - TOP, kBorder);
    const int titleWidth = panelWidth - 2 * PAD;
    const int titleFont = rail.title && g.textWidth(GF_UI_24, rail.title) > titleWidth ? GF_UI_19 : GF_UI_24;
    fittedText(c, g, titleFont, LEFT + PAD, TOP + 33, titleWidth, rail.title, kText);
    c.fillRect(LEFT + PAD, TOP + 44, titleWidth, 1, kBorder);
    int x = LEFT + PAD;
    int clippedColumn = -1;
    for (int i = 0; i < rail.columnCount; ++i) {
        if (drawColumn(c, g, rail, i, x, widths[i], TOP + 64)) clippedColumn = i;
        x += widths[i] + gap;
    }
    if (clippedColumn >= 0) {
        const LeftRailRow row = rail.rowAt(rail.context, clippedColumn, rail.columns[clippedColumn].selected);
        drawSelectedLabel(c, g, titleWidth, row.label);
    }
    fittedText(c, g, GF_UI_19, LEFT + PAD, BOTTOM - 38, titleWidth, rail.status, kAmber);
    fittedText(c, g, GF_UI_19, LEFT + PAD, BOTTOM - 16, titleWidth, rail.footer, kText);
}

LeftRailResult handleLeftRail(Action action, LeftRail &rail, LeftRailHorizontal horizontal) {
    if (!valid(rail)) return LEFT_RAIL_IGNORED;
    if (action == ACT_MENU || action == ACT_BACK) return LEFT_RAIL_CANCEL;
    if (rail.columnCount == 1 && action == ACT_NAV_LEFT && horizontal == LEFT_RAIL_BACK_ON_LEFT)
        return LEFT_RAIL_CANCEL;
    if (rail.activeColumn < 0 || rail.activeColumn >= rail.columnCount) return LEFT_RAIL_IGNORED;
    if (rail.columnCount == 2 && (action == ACT_NAV_LEFT || action == ACT_NAV_RIGHT)) {
        const int next = action == ACT_NAV_LEFT ? 0 : 1;
        if (next == rail.activeColumn) return LEFT_RAIL_IGNORED;
        if (!rail.columns[next].enabled) return LEFT_RAIL_UNAVAILABLE;
        rail.activeColumn = next;
        return LEFT_RAIL_MOVED;
    }
    LeftRailColumn &column = rail.columns[rail.activeColumn];
    if (action == ACT_CONFIRM) {
        if (!column.enabled || column.selected < 0 || column.selected >= column.count)
            return LEFT_RAIL_UNAVAILABLE;
        const LeftRailRow row = rail.rowAt(rail.context, rail.activeColumn, column.selected);
        return row.visible && row.enabled ? LEFT_RAIL_CONFIRM : LEFT_RAIL_UNAVAILABLE;
    }
    if (!column.enabled || column.count <= 0) return LEFT_RAIL_IGNORED;
    int step = 0;
    switch (action) {
        case ACT_NAV_UP:   case ACT_DIAL_MAIN_CCW: case ACT_DIAL_SUB_CCW: step = -1; break;
        case ACT_NAV_DOWN: case ACT_DIAL_MAIN_CW: case ACT_DIAL_SUB_CW: step = 1; break;
        case ACT_NAV_LEFT:  if (horizontal == LEFT_RAIL_STEP_HORIZONTAL) step = -1; break;
        case ACT_NAV_RIGHT: if (horizontal == LEFT_RAIL_STEP_HORIZONTAL) step = 1; break;
        default: break;
    }
    if (!step) return LEFT_RAIL_IGNORED;
    int pick = column.selected >= 0 && column.selected < column.count ? column.selected : step > 0 ? -1 : 0;
    for (int i = 0; i < column.count; ++i) {
        pick = (pick + step + column.count) % column.count;
        const LeftRailRow row = rail.rowAt(rail.context, rail.activeColumn, pick);
        if (!row.visible || (rail.skipDisabled && !row.enabled)) continue;
        if (pick == column.selected) return LEFT_RAIL_IGNORED;
        column.selected = pick;
        return LEFT_RAIL_MOVED;
    }
    return LEFT_RAIL_IGNORED;
}

} // namespace uicore
