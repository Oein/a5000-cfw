// c++ -std=c++11 -Wall -Wextra -o /tmp/ww test/host/worker_watch_test.cpp && /tmp/ww
#include "../../platform/a5000-inproc/worker_watch.h"
#include <stdio.h>
static int bad;
static void ck(const char *n, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", n); bad += !ok; }
int main() {
    { WorkerWatch w = WorkerWatch(); ck("no beat yet: stock", !w.alive(100000)); }
    { WorkerWatch w = WorkerWatch(); w.beat(1000);
      ck("fresh beat: ours", w.alive(4999)); ck("fresh beat asks nothing", w.askedBeat == 0); }
    { WorkerWatch w = WorkerWatch(); w.beat(1000);           // photo save: 10.7 s without a beat, MENU at 8 s
      ck("slow: first key ours", w.alive(9000)); ck("slow: second key in the grace period ours", w.alive(12999));
      w.beat(11700); ck("slow: beat clears it", w.alive(13100));
      ck("slow again: a new grace period", w.alive(20000) && w.alive(23999) && !w.alive(24000)); }
    { WorkerWatch w = WorkerWatch(); w.beat(1000);           // hung
      ck("hung: first key ours", w.alive(60000)); ck("hung: stock after the grace period", !w.alive(64000));
      ck("hung: stays with stock", !w.alive(64001) && !w.alive(600000));
      w.beat(700000); ck("worker back: ours", w.alive(700001)); }
    { WorkerWatch w = WorkerWatch(); w.beat(1000); bool all = true;   // steady key repeats must not extend it
      for (long t = 5000; t < 9000; t += 50) all = all && w.alive(t);
      ck("hung: repeats do not extend the grace period", all && !w.alive(9000)); }
    printf("%s\n", bad ? "FAILED" : "all passed");
    return bad != 0;
}
