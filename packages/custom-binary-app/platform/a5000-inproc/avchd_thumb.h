// The stock's own thumbnail of an AVCHD clip, read from the card's AV index (docs/RE/playback/0008).
#pragma once

namespace a5kinproc {

enum { AVCHD_THUMB_MAX = 0x3000 };      // one slot of AVIN0001.INT

// mts = <card>/PRIVATE/AVCHD/BDMV/STREAM/nnnnn.MTS. Copies the clip's 160x120 JPEG to buf (AVCHD_THUMB_MAX
// bytes) and returns its length, or 0 when the index does not give a picture for this clip beyond doubt.
// Opens the files read-only and reads a few hundred bytes of the index.
extern void (*avchdStep)();   // if set: called after each playlist and each index entry that was read
extern int (*avchdCancel)();  // if set: abort before the next index read
int avchdThumb(const char *mts, unsigned char *buf);

// One-based playback day and clip indexes for a stream file.
bool avchdPosition(const char *mts, int *group, int *item);

// The camera's protection of one clip, kept in its playlist (docs/RE/playback/0014).
bool avchdProtected(const char *mts);

}
