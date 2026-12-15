// Core logging routes to the platform Log interface. Set once in App::init.
#pragma once
namespace uicore {
class Log;
void log_set(Log *l);
void logf(const char *fmt, ...);   // printf-style, newline handled by the sink
// Worker liveness beat. The platform may install a function (e.g. the a5000 input hook's heartbeat,
// docs/RE/input/0004); the core calls beat() between the steps of any long pass (each loop phase,
// each menu row) so the heartbeat stays fresh while the worker is alive and only goes stale when one
// single step hangs.
void beat_set(void (*fn)());
void beat();
}
