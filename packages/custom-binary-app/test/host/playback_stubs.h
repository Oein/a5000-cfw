#pragma once
// Include after playback_inproc.cpp.
// The camera's file and movie models are not part of this test.
namespace a5kinproc {
bool editBegin(Engine *, int, const int *, int, PbSource *) { return false; }
void editStatus(Engine *, uicore::MediaJob *) {}
void editEnd(Engine *) {}
bool movieOpen(Engine *, const PbFile &) { return false; }
void movieStatus(Engine *, uicore::MovieStatus *) {}
void movieCommand(Engine *, int) {}
void movieClose(Engine *) {}
void playbackClosed(Engine *) {}
int playbackPref(Engine *, int) { return -1; }
void setPlaybackPref(Engine *, int, int) {}
}
