// When the capture hold (display_rigel.cpp captureHoldTick) starts for the flipped panel, and when our menu
// ends it. Pure logic, no engine access, so test/host/capture_hold_test.cpp can check it on the host.
#pragma once

// Drive group 7 answers 6 for BOTH the ordinary 2 s self-timer and the self-portrait timer (panel flipped,
// Self-portrait/-timer On), so the drive alone cannot tell them apart. The timer kind can (display/0016 s9):
// @M00F selector 20 parameter 0x149 is 0 = 10 s, 1 = 2 s, 2 = no timer, 4 = the 3 s self-portrait timer. The
// stock shooting view sets kind 4 only when it enters its self-portrait mode (viewUnified2 +0x126EB8).
enum { DRIVE_SELF_TIMER_2S = 6, TIMER_KIND_SEL = 20, TIMER_KIND_PARAM = 0x149, TIMER_KIND_SELF_PORTRAIT = 4 };

// drive / timerKind: -1 = unreadable. Unknown is not self-portrait: our UI keeps the panel and the keys.
static inline bool isSelfPortraitTimer(int drive, int timerKind) {
    return drive == DRIVE_SELF_TIMER_2S && timerKind == TIMER_KIND_SELF_PORTRAIT;
}

// MENU pressed during a hold goes to our UI, which opens its menu. The hold must end then, or the menu stays
// behind the stock picture. screenOpen: a screen of ours covers the shooting screen. lastKey: the last key
// pressed, so a menu that was already open when the shutter started the hold does not end it. Without our
// own OSD plane the stock must have released the shared buffer first.
static inline bool menuEndsHold(bool screenOpen, unsigned lastKey, bool ownPlane, bool stockHoldsBuffer) {
    return screenOpen && lastKey == 0x11 && (ownPlane || !stockHoldsBuffer);
}
