// Host test: compile with -I packages/custom-firmware/src and link with -ldl.
// Guard status, monotonic time, OSAL and the power-state file are all mocked.
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static FILE *guard_stream(const char *, const char *);
static int monotonic_clock(clockid_t, struct timespec *);
static int advance_clock(useconds_t);
static int fake_open(const char *, int, ...);
static ssize_t fake_write(int, const void *, size_t);
static int fake_close(int);
#define fopen guard_stream
#define clock_gettime monotonic_clock
#define usleep advance_clock
#define open fake_open
#define write fake_write
#define close fake_close
#include "native_shutdown.c"
#undef fopen
#undef clock_gettime
#undef usleep
#undef open
#undef write
#undef close

static char guard_up[] = "state=UP sub=- hold=0 dirty=0 odirty=0 watch=0 opn=3 base=3 prb=0 nonce=0011223344556677 usb=idle format=idle why=none\n";
static char guard_away[] = "state=AWAY sub=- hold=0 dirty=0 odirty=0 watch=0 opn=3 base=3 prb=0 nonce=0011223344556677 usb=idle format=idle why=removed\n";
static char guard_detached[] = "state=DETACHED sub=- hold=0 dirty=9 odirty=9 watch=74 opn=3 base=3 prb=0 nonce=0011223344556677 usb=idle format=ready why=explicit Format detach\n";
static char guard_exported[] = "state=DETACHED sub=- hold=0 dirty=9 odirty=0 watch=74 opn=3 base=3 prb=0 nonce=0011223344556677 usb=failed format=idle why=explicit USB detach\n";
static char guard_latched[] = "state=LATCHED sub=- hold=0 dirty=9 odirty=9 watch=0 opn=3 base=3 prb=0 nonce=0011223344556677 usb=idle format=idle why=full\n";
static char guard_dirty[] = "state=UP sub=- hold=0 dirty=1 odirty=1 watch=0 opn=3 base=3 prb=0 nonce=0011223344556677 usb=idle format=idle why=none\n";
static char *guard = guard_up;
static unsigned dirty_reads;             // reads after the UI drained that still see an unsaved row
static unsigned guard_reads, polls, ready_at, lose_guard, media_calls, camera_calls, phase_replies;
static unsigned long simulated_us;
static unsigned queued[5];
static unsigned initial_calls, user_calls, opens, writes;
static int (*upm_receiver)(const void *);

static int fake_open(const char *path, int flags, ...) {
    assert(strcmp(path, "/sys/power/state") == 0 && flags == (O_WRONLY | O_SYNC));
    ++opens;
    return 123;
}

static ssize_t fake_write(int fd, const void *buffer, size_t length) {
    assert(fd == 123 && length == 3 && !memcmp(buffer, "mem", length));
    ++writes;
    return length;
}

static int fake_close(int fd) {
    assert(fd == 123);
    return 0;
}

static FILE *guard_stream(const char *path, const char *mode) {
    assert(strcmp(path, "/proc/a5k_emunand") == 0 && strcmp(mode, "r") == 0);
    ++guard_reads;
    if (guard == guard_dirty && !dirty_reads--) guard = guard_up;
    return fmemopen(guard, strlen(guard), "r");
}

static int monotonic_clock(clockid_t clock, struct timespec *time) {
    assert(clock == CLOCK_MONOTONIC);
    time->tv_sec = simulated_us / 1000000;
    time->tv_nsec = simulated_us % 1000000 * 1000;
    return 0;
}

static int advance_clock(useconds_t us) {
    simulated_us += us;
    return 0;
}

static int allocate(unsigned queue, unsigned **message, int bytes, int wait) {
    static unsigned outbound[5];
    assert((queue == UPM_QUEUE || queue == LAUNCHER_QUEUE) && bytes == 16 && wait == 1);
    *message = &outbound[1];
    return 0;
}

static int send(unsigned queue, unsigned *message) {
    if (queue == LAUNCHER_QUEUE) {
        assert(message[-1] == LAUNCHER_QUEUE);
        memcpy(queued, message - 1, sizeof queued);
    } else if (message[0] == OWNER_READY) {
        assert(queue == UPM_QUEUE && message[-1] == LAUNCHER_QUEUE);
        assert(shutdown.phase == FAILED && upm_receiver);
        const unsigned early_off[5] = { UPM_QUEUE, INACT, MECHANICAL_OFF, WARM_OFF, 31 };
        assert(upm_receiver(&early_off[1]) == 0);
        assert(!polls && !media_calls && !camera_calls);
    } else {
        assert(queue == UPM_QUEUE && message[-1] == LIFECYCLE_QUEUE);
        assert((message[0] == OFF_COMPLETE && (message[1] == 1 || message[1] == 2)) ||
               (message[0] == USER_SUSPEND_COMPLETE && message[1] == 1));
        ++phase_replies;
    }
    return 0;
}

static int receive(unsigned queue, void **message, int timeout) {
    assert(queue == LAUNCHER_QUEUE && timeout == 1000);
    *message = &queued[1];
    return 0;
}

static int release(unsigned queue, void *message) {
    assert(queue == LAUNCHER_QUEUE && message == &queued[1]);
    return 0;
}

static int quiesce(void) {
    ++polls;
    assert(media_calls == 0 && camera_calls == 0 && guard_reads == 1);
    if (!ready_at || polls < ready_at) return 0;
    if (lose_guard) guard = guard_away;
    if (dirty_reads) guard = guard_dirty;
    return 1;
}

static void media_inact(int mode) {
    assert(mode == 4 && media_calls == 0 && camera_calls == 0);
    if (shutdown.quiesce_ui) assert(polls == ready_at && guard_reads >= 2 && guard != guard_dirty);
    ++media_calls;
}

static void camera_inact(void) {
    assert(camera_calls == 0 && media_calls == 1);
    ++camera_calls;
}

static int register_queue(unsigned queue, void *buffer, int (*callback)(const void *), void *cookie) {
    assert(queue == LIFECYCLE_QUEUE && buffer && callback && !cookie);
    upm_receiver = callback;
    return 0;
}

static void native_initial(int mode) {
    assert(mode == 4 && !native_shutdown_accepts_background_work());
    ++initial_calls;
}

static void native_user(int mode) {
    assert(mode == 4 && !native_shutdown_accepts_background_work());
    ++user_calls;
}

static void *resolve(const char *library, const char *symbol) {
    (void)library;
    if (strcmp(symbol, "osal_reg_sync_msg_queue_cb") == 0) return register_queue;
    if (strcmp(symbol, "osal_valloc_msg_wait") == 0) return allocate;
    if (strcmp(symbol, "osal_snd_msg") == 0) return send;
    if (strcmp(symbol, "InfraMediaPwrMgr_inact") == 0) return media_inact;
    if (strcmp(symbol, "CameraBackground_inact") == 0) return camera_inact;
    for (int i = 0; i < PARTICIPANT_COUNT; ++i)
        if (strcmp(symbol, participants[i].symbol) == 0)
            return participants[i].initial ? native_initial : native_user;
    assert(!"unexpected symbol");
    return NULL;
}

static void reset(void) {
    memset(&shutdown, 0, sizeof shutdown);
    native_shutdown_set_nonce("0011223344556677");
    native_shutdown_set_ui_quiesce(quiesce);
    shutdown.phase = ACTIVE;
    shutdown.allocate = allocate;
    shutdown.send = send;
    shutdown.release = release;
    shutdown.media_inact = media_inact;
    shutdown.camera_inact = camera_inact;
    mechanical_refused = 0;
    appfw_cancel_phase = CANCEL_IDLE;
    appfw_cancel_enabled = 1;
    guard_reads = polls = simulated_us = lose_guard = media_calls = camera_calls = phase_replies = 0;
    initial_calls = user_calls = opens = writes = 0;
    upm_receiver = NULL;
    ready_at = 1;
    guard = guard_up;
}

static void off(unsigned factor, unsigned type, unsigned next_boot) {
    queued[0] = LAUNCHER_QUEUE;
    queued[1] = INACT;
    queued[2] = factor;
    queued[3] = type;
    queued[4] = next_boot;
    native_shutdown_service(receive, release);
}

static void inact_complete(uint16_t member) {
    queued[1] = INACT_COMPLETE;
    memcpy(&queued[2], &member, sizeof member);
    native_shutdown_service(receive, release);
}

static void later_phase(unsigned op) {
    queued[0] = LAUNCHER_QUEUE;
    queued[1] = op;
    native_shutdown_service(receive, release);
}

int main(void) {
    reset();
    ready_at = 4;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && polls == 4 && guard_reads == 2);
    assert(media_calls == 1 && camera_calls == 1);
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(polls == 4 && media_calls == 1 && camera_calls == 1);
    inact_complete(0xf8);
    inact_complete(0xf8);
    assert(phase_replies == 0);
    inact_complete(0x102);
    inact_complete(0x102);
    assert(shutdown.phase == WAITING_FOR_INITIAL && phase_replies == 1);
    puts("PASS pending UI drains before both native inact calls, duplicate requests and replies are ignored");

    reset();
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && polls == 1 && simulated_us == 0);
    assert(media_calls == 1 && camera_calls == 1);
    puts("PASS already-drained UI reaches ordinary lever OFF without waiting");

    reset();
    dirty_reads = 3;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && guard_reads == 5 && simulated_us == 300000);
    assert(media_calls == 1 && camera_calls == 1);
    puts("PASS a row still being written after the UI drained delays the lever OFF and does not refuse it");

    reset();
    dirty_reads = 1000;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == FAILED && native_shutdown_mechanical_refused() && !media_calls && !camera_calls);
    dirty_reads = 0;
    puts("PASS a row that never gets written still refuses the OFF");

    reset();
    ready_at = 2;
    off(8, WARM_OFF, 33);
    assert(shutdown.phase == WAITING_FOR_INACT && polls == 2 && guard_reads == 2);
    assert(media_calls == 1 && camera_calls == 1);
    puts("PASS admitted auto power save uses the same UI boundary");

    reset();
    native_shutdown_set_ui_quiesce(NULL);
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && !polls && guard_reads == 1);
    assert(media_calls == 1 && camera_calls == 1);
    puts("PASS absent UI ABI preserves the prior native lifecycle");

    reset();
    guard = guard_away;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == FAILED && native_shutdown_mechanical_refused());
    assert(!polls && !media_calls && !camera_calls);
    guard = guard_up;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(!polls && !media_calls && !camera_calls);
    puts("PASS away card and already-refused OFF never trigger UI quiescence");

    reset();
    guard = guard_detached;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && media_calls == 1);
    assert(!native_shutdown_verified_return());
    reset();
    guard = guard_exported;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && media_calls == 1);
    reset();
    guard = guard_latched;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == FAILED && !media_calls);
    puts("PASS a card given up for the session may power off, a latched guard may not");

    reset();
    off(SETTING_RESET_OFF, WARM_OFF, 32);
    assert(shutdown.phase == WAITING_FOR_INACT && media_calls == 1);
    reset();
    off(SETTING_RESET_OFF, 28, 32);
    assert(shutdown.phase == FAILED && !media_calls);
    puts("PASS a setting reset restarts through the warm off only");

    reset();
    off(PROTECTIVE_OFF, COLD_OFF, 31);
    assert(shutdown.phase == WAITING_FOR_INACT && media_calls == 1);
    reset();
    guard = guard_away;
    off(PROTECTIVE_OFF, COLD_OFF, 31);
    assert(shutdown.phase == FAILED && !media_calls);
    guard = guard_up;
    puts("PASS overheating switches off through the guarded suspend");

    reset();
    off(8, WARM_OFF, 31);
    assert(shutdown.phase == FAILED && !native_shutdown_mechanical_refused());
    assert(!polls && !guard_reads && !media_calls && !camera_calls);
    puts("PASS unsupported timer request never triggers UI quiescence");

    reset();
    ready_at = 0;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == FAILED && native_shutdown_mechanical_refused());
    assert(polls == 400 && simulated_us == 4000000 && guard_reads == 1);
    assert(!media_calls && !camera_calls && !phase_replies);
    puts("PASS blocked UI reaches a monotonic deadline without advancing native shutdown");

    reset();
    lose_guard = 1;
    off(MECHANICAL_OFF, WARM_OFF, 31);
    assert(shutdown.phase == FAILED && native_shutdown_mechanical_refused());
    assert(polls == 1 && guard_reads == 2 && !media_calls && !camera_calls && !phase_replies);
    puts("PASS card loss during UI drain fails the second guard admission");
    reset();
    shutdown.phase = WAITING_FOR_ARM;
    guard = guard_away;
    assert(native_shutdown_arm(resolve, release) == 0 && !upm_receiver);
    guard = guard_up;
    assert(native_shutdown_arm(resolve, release) == 1);
    assert(native_shutdown_accepts_background_work() && queued[1] == INACT);
    assert(!polls && !media_calls && !camera_calls);
    guard_reads = 0;
    ready_at = 2;
    native_shutdown_service(receive, release);
    assert(shutdown.phase == WAITING_FOR_INACT && !native_shutdown_accepts_background_work());
    assert(polls == 2 && media_calls == 1 && camera_calls == 1);
    inact_complete(0xf8);
    inact_complete(0x102);
    later_phase(INITIAL_SUSPEND);
    later_phase(USER_SUSPEND);
    later_phase(ENTER_SUSPEND);
    assert(shutdown.phase == FAILED && !native_shutdown_accepts_background_work());
    assert(phase_replies == 3 && initial_calls && user_calls && initial_calls + user_calls == PARTICIPANT_COUNT);
    assert(opens == 1 && writes == 1);
    puts("PASS early OFF queued during late ownership arms before UI quiesce and services all native phases");
    return 0;
}
