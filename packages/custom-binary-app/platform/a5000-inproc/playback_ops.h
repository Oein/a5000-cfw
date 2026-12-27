// Playback functions that stock keeps in its own views, run behind our gallery (docs/RE/playback/0014).
// The stock playback view is opened under our picture (g_hostedView) and never gets a key. It only makes the
// model tree active; every command is sent here. Called from the UI worker, polled once per frame.
#pragma once
#include "uicore/platform.h"

namespace a5kinproc {
class Engine;

// Where the stock browser lists a file: view mode (0 still, 1 MP4, 2 AVCHD) and the 1-based indexes in it.
struct PbFile { int mode, group, item; };

class PbSource {
public:
    virtual ~PbSource() {}
    virtual bool locate(int key, PbFile *out) = 0;       // now; the indexes move when files are deleted
    virtual bool changed(int key, int edit) = 0;         // the card shows the result of this MediaEdit
};

bool editBegin(Engine *eng, int edit, const int *keys, int count, PbSource *source);
void editStatus(Engine *eng, uicore::MediaJob *out);
void editEnd(Engine *eng);

bool movieOpen(Engine *eng, const PbFile &file);
void movieStatus(Engine *eng, uicore::MovieStatus *out);
void movieCommand(Engine *eng, int command);
void movieClose(Engine *eng);

int  playbackPref(Engine *eng, int which);
void setPlaybackPref(Engine *eng, int which, int value);
void playbackClosed(Engine *eng);                        // put the user's View Mode back
int  playbackRestores();                                 // how often that has finished: menu rows are read again
}
