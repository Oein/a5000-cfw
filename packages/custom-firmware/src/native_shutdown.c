/* Guarded terminal shutdown in the Sony 1.10 emulator.
 * The stock AppFw and kernel UPM retain their normal lifecycle ownership.
 * See RUNG2_IMPLEMENTATION_SPEC.md §7.49.134 and §7.49.142.
 */
/* Keeps sscanf at GLIBC_2.4: without it C99 mode selects __isoc99_sscanf (GLIBC_2.7). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "native_shutdown.h"
#ifdef NATIVE_SERVICES
#include "native_services.h"
#endif

#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum {
    UPM_QUEUE = 0x920021,
    LAUNCHER_QUEUE = 0x94016a,
    APPFW_QUEUE = 0x920168,
    LIFECYCLE_QUEUE = 0x920169,
    REMOVE_OFF_FACTOR = 0x920142,
    INACT = 0x920143,
    INACT_COMPLETE = 0x940122,
    OFF_COMPLETE = 0x920144,
    OFF_CANCEL = 0x920145,
    OFF_CANCEL_COMPLETE = 0x920146,
    INITIAL_SUSPEND = 0x92014b,
    USER_SUSPEND = 0x92014d,
    USER_SUSPEND_COMPLETE = 0x92014e,
    ENTER_SUSPEND = 0x92014f,
    OWNER_READY = 0x92016e,
    MECHANICAL_OFF = 7,
    SETTING_RESET_OFF = 12,
    PROTECTIVE_OFF = 29,        /* overheating and system error (display/0018 section 6) */
    WARM_OFF = 27,
    COLD_OFF = 28,              /* same suspend; upm also marks the RAM image as not resumable */
    CANCEL_OK = 3,
    GUARD_POLL_INTERVAL_US = 100000,
    /* The card ownership checker's read-only probe can last up to five seconds. */
    GUARD_OFF_POLLS = 51,
    UI_QUIESCE_TIMEOUT_S = 4,
    UI_QUIESCE_POLL_US = 10000,
};

enum shutdown_phase {
    WAITING_FOR_ARM, ACTIVE, WAITING_FOR_INACT, WAITING_FOR_INITIAL,
    WAITING_FOR_USER, WAITING_FOR_SUSPEND, FAILED
};

typedef void (*suspend_fn)(int mode);
typedef int (*osal_sync_callback)(const void *message, void *cookie);
typedef int (*osal_register_sync)(unsigned queue, void *buffer,
                                  osal_sync_callback callback, void *cookie);

enum appfw_cancel_phase {
    CANCEL_IDLE, CANCEL_REQUESTED, CANCEL_ACKNOWLEDGED
};

struct participant {
    const char *library;
    const char *symbol;
    int initial;
};

#define OBJ "/usr/lib/libObj.so"
static const struct participant participants[] = {
    { "/usr/lib/libOnDemandLoader.so", "odl_sus", 0 },
    { "/usr/lib/arbiter.so", "ABT_sus", 0 },
    { OBJ, "infra_input_sus", 0 },
    { OBJ, "grm_sus", 0 },
    { OBJ, "DDSUserSus", 0 },
    { OBJ, "uxengine_sus", 0 },
    { OBJ, "infra_indctr_sus", 1 },
    { OBJ, "infra_hotshoe_sus", 1 },
    { OBJ, "infra_dial_sus", 1 },
    { OBJ, "infra_lanc_sus", 1 },
    { "/usr/lib/libInputServant.so", "input_servant_sus", 1 },
    { "/usr/lib/libScalarDaemon.so", "ScalarDaemon_Sus", 1 },
    { OBJ, "Selector_sus", 0 },
    { OBJ, "udate_sus", 1 },
    { OBJ, "InfraAvbbc_Sus", 1 },
    { OBJ, "InfraMediaConfig_Suspend", 1 },
    { "/usr/lib/libInfraMediaCommon.so", "mcmn_suspend", 1 },
    { OBJ, "InfraEyeFiControl_Suspend", 1 },
    { "/usr/lib/libInfraMediaDetect.so", "InfraMediaDetect_Suspend", 1 },
    { "/usr/lib/libInfraHdmi.so", "HDMI_sus", 1 },
    { OBJ, "CEC_sus", 1 },
};

enum { PARTICIPANT_COUNT = sizeof participants / sizeof participants[0] };

static struct {
    enum shutdown_phase phase;
    unsigned inact_complete;
    char nonce_token[sizeof(" nonce=0000000000000000 ")];
    int (*allocate)(unsigned, unsigned **, int, int);
    int (*send)(unsigned, unsigned *);
    shutdown_release_fn release;
    shutdown_ui_quiesce_fn quiesce_ui;
    suspend_fn suspend[PARTICIPANT_COUNT];
    void (*media_inact)(int);
    void (*camera_inact)(void);
} shutdown;

/* The launcher records a late refusal. The AppFw callback owns cancellation. */
static int mechanical_refused;
static int appfw_cancel_enabled;
static int appfw_cancel_phase;
static osal_sync_callback appfw_upm_callback;

void native_shutdown_set_nonce(const char *nonce) {
    snprintf(shutdown.nonce_token, sizeof shutdown.nonce_token, " nonce=%.16s ", nonce);
}

void native_shutdown_set_ui_quiesce(shutdown_ui_quiesce_fn quiesce) {
    shutdown.quiesce_ui = quiesce;
}

int native_shutdown_mechanical_refused(void) {
    return __sync_val_compare_and_swap(&mechanical_refused, 0, 0) ||
           __sync_val_compare_and_swap(&appfw_cancel_phase, 0, 0) != CANCEL_IDLE;
}

/* The card is given up for this session (Format, USB storage, or removed for good) and nothing can bring it back.
 * The module drops the unsaved rows at suspend and still prevents a hot resume (docs/RE/boot/0026). */
static int guard_status_detached(const char *status) {
    return strncmp(status, "state=DETACHED sub=- ", 21) == 0;
}

static int read_owned_guard_status(char *status, size_t size) {
    FILE *file = fopen("/proc/a5k_emunand", "r");
    if (!file) return 0;
    int has_status = fgets(status, size, file) != NULL;
    fclose(file);
    if (!has_status) return 0;
    char *reason = strstr(status, " why=");
    if (!reason) return 0;
    reason[1] = '\0';
    return shutdown.nonce_token[0] && strstr(status, shutdown.nonce_token) &&
           /* A USB storage session leaves the detached guard at usb=failed. */
           (guard_status_detached(status) || strstr(status, " usb=idle ")) &&
           (strstr(status, " format=idle ") || strstr(status, " format=ready "));
}

static int guard_status_ready(const char *status) {
    if (strncmp(status, "state=UP sub=- ", 15) != 0 || !strstr(status, " format=idle ") ||
        !strstr(status, " hold=0 ") || !strstr(status, " dirty=0 odirty=0 "))
        return 0;

    const char *ownership = strstr(status, " watch=");
    int heartbeat, openers, baseline, probe;
    if (!ownership || sscanf(ownership, " watch=%d opn=%d base=%d prb=%d",
                             &heartbeat, &openers, &baseline, &probe) != 4 ||
        heartbeat < 0 || heartbeat > 4 || baseline <= 0 || openers != baseline || probe != 0)
        return 0;
    return 1;
}

static int verified_guard(unsigned attempts) {
    char status[512] = "";
    for (unsigned attempt = 0; attempt < attempts; ++attempt) {
        status[0] = '\0';
        if (!read_owned_guard_status(status, sizeof status) ||
            (strncmp(status, "state=UP ", 9) != 0 && !guard_status_detached(status)))
            break;
        if (guard_status_ready(status) || guard_status_detached(status)) {
            fprintf(stderr, "[shutdown] guard %s\n", status);
            return 1;
        }
        if (attempt + 1 < attempts) {
            if (!attempt)
                fprintf(stderr, "[shutdown] waiting for clean guard admission (%s)\n", status);
            usleep(GUARD_POLL_INTERVAL_US);
        }
    }
    if (attempts > 1)
        fprintf(stderr, "[shutdown] refused guard admission (%s)\n",
                status[0] ? status : "guard status unavailable");
    return 0;
}

unsigned native_shutdown_verified_return(void) {
    char status[512];
    if (shutdown.phase != ACTIVE ||
        !read_owned_guard_status(status, sizeof status) ||
        !guard_status_ready(status))
        return 0;

    unsigned token, verified;
    const char *receipt = strstr(status, " vtok=");
    if (!receipt || sscanf(receipt, " vtok=%u vok=%u", &token, &verified) != 2 ||
        token != verified)
        return 0;
    return verified;
}

int native_shutdown_accepts_background_work(void) {
    return shutdown.phase == ACTIVE;
}

static int send_message(unsigned target, unsigned source, unsigned opcode,
                        unsigned first, unsigned second, unsigned third) {
    unsigned *message = NULL;
    int rc = shutdown.allocate(target, &message, 16, 1);
    if (rc) return rc;
    message[-1] = source;
    message[0] = opcode;
    message[1] = first;
    message[2] = second;
    message[3] = third;
    rc = shutdown.send(target, message);
    if (rc) shutdown.release(target, message);
    return rc;
}

static int appfw_upm_handler(const void *raw, void *cookie) {
    const unsigned *message = raw;
    if (!message || message[-1] != UPM_QUEUE ||
        (message[0] != INACT && message[0] != OFF_CANCEL) ||
        message[1] != MECHANICAL_OFF || message[2] != WARM_OFF ||
        !__sync_val_compare_and_swap(&appfw_cancel_enabled, 0, 0))
        return appfw_upm_callback(raw, cookie);

    /* AppFw stops media notification before the launcher sees INACT. Remove
     * the factor while UPM can still ask AppFw to acknowledge cancellation. */
    if (message[0] == INACT) {
        char status[512];
        if (read_owned_guard_status(status, sizeof status) &&
            strncmp(status, "state=AWAY ", 11) == 0) {
            int previous = __sync_lock_test_and_set(&appfw_cancel_phase, CANCEL_REQUESTED);
            if (previous == CANCEL_REQUESTED) return 0;
            int rc = send_message(UPM_QUEUE, APPFW_QUEUE, REMOVE_OFF_FACTOR, MECHANICAL_OFF, 0, 0);
            if (!rc) {
                fprintf(stderr, "[shutdown] refused mechanical OFF while guarded card is away\n");
                return 0;
            }
            __sync_lock_test_and_set(&appfw_cancel_phase, previous);
            fprintf(stderr, "[shutdown] native OFF cancellation request failed (%d)\n", rc);
        }
    } else if (__sync_val_compare_and_swap(&appfw_cancel_phase, 0, 0) == CANCEL_REQUESTED) {
        int rc = send_message(UPM_QUEUE, APPFW_QUEUE, OFF_CANCEL_COMPLETE, CANCEL_OK, APPFW_QUEUE, 0);
        if (!rc)
            __sync_lock_test_and_set(&appfw_cancel_phase, CANCEL_ACKNOWLEDGED);
        fprintf(stderr, "[shutdown] native OFF cancellation response send=%d\n", rc);
        return rc;
    }
    return appfw_upm_callback(raw, cookie);
}

/* Only the shutdown build exports this registration wrapper. AppFw keeps
 * its original callback and cookie for all other traffic. */
int osal_reg_sync_msg_queue_cb(unsigned queue, void *buffer,
                               osal_sync_callback callback, void *cookie) {
    void *handle = dlopen("/usr/lib/libosal_uipc.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!handle) return -1024;
    osal_register_sync reg = (osal_register_sync)dlsym(handle, "osal_reg_sync_msg_queue_cb");
    int rc = -1024;
    if (reg) {
        if (queue == APPFW_QUEUE && callback) {
            osal_sync_callback original = appfw_upm_callback;
            appfw_upm_callback = callback;
            rc = reg(queue, buffer, appfw_upm_handler, cookie);
            if (rc) appfw_upm_callback = original;
        } else {
            rc = reg(queue, buffer, callback, cookie);
        }
    }
    dlclose(handle);
    return rc;
}

static int accept_upm_command(const void *raw) {
    const unsigned *message = raw;
    if (!message || message[-1] != UPM_QUEUE) return -1024;
    switch (message[0]) {
    case INACT:
    case INITIAL_SUSPEND:
    case USER_SUSPEND:
    case ENTER_SUSPEND:
        /* Queue the kernel request to our own worker before running callbacks. */
        return send_message(LAUNCHER_QUEUE, LAUNCHER_QUEUE, message[0],
                            message[1], message[2], message[3]);
    default:
        return -1024;
    }
}

int native_shutdown_arm(shutdown_resolve_fn resolve, shutdown_release_fn release) {
    if (shutdown.phase != WAITING_FOR_ARM) return -1;
    if (!verified_guard(1)) return 0;

    const char *osal = "/usr/lib/libosal_uipc.so";
    static unsigned queue_buffer[128];
    typedef int (*register_queue_fn)(unsigned, void *, int (*)(const void *), void *);
    register_queue_fn register_queue = (register_queue_fn)resolve(osal, "osal_reg_sync_msg_queue_cb");
    shutdown.release = release;
    shutdown.allocate = (int (*)(unsigned, unsigned **, int, int))resolve(osal, "osal_valloc_msg_wait");
    shutdown.send = (int (*)(unsigned, unsigned *))resolve(osal, "osal_snd_msg");
    shutdown.media_inact = (void (*)(int))resolve(OBJ, "InfraMediaPwrMgr_inact");
    shutdown.camera_inact = (void (*)(void))resolve(OBJ, "CameraBackground_inact");

    shutdown.phase = FAILED;
    if (!register_queue || !shutdown.allocate || !shutdown.send ||
        !shutdown.media_inact || !shutdown.camera_inact) {
        fprintf(stderr, "[shutdown] native lifecycle entry point missing\n");
        return -1;
    }
    for (int i = 0; i < PARTICIPANT_COUNT; ++i) {
        shutdown.suspend[i] = (suspend_fn)resolve(participants[i].library, participants[i].symbol);
        if (!shutdown.suspend[i]) {
            fprintf(stderr, "[shutdown] unresolved %s\n", participants[i].symbol);
            return -1;
        }
    }
    int rc = register_queue(LIFECYCLE_QUEUE, queue_buffer, accept_upm_command, NULL);
    if (rc) {
        fprintf(stderr, "[shutdown] native queue registration failed (%d)\n", rc);
        return -1;
    }
    rc = send_message(UPM_QUEUE, LAUNCHER_QUEUE, OWNER_READY, LIFECYCLE_QUEUE, 0, 0);
    if (rc) {
        fprintf(stderr, "[shutdown] native lifecycle readiness send failed (%d)\n", rc);
        return -1;
    }
    shutdown.phase = ACTIVE;
    __sync_bool_compare_and_swap(&appfw_cancel_enabled, 0, 1);
    fprintf(stderr, "[shutdown] guarded mechanical owner ready\n");
    return 1;
}

static void complete_phase(unsigned opcode, unsigned parameter) {
    int rc = send_message(UPM_QUEUE, LIFECYCLE_QUEUE, opcode, parameter, LIFECYCLE_QUEUE, 0);
    fprintf(stderr, "[shutdown] native completion %#x (%u) send=%d\n", opcode, parameter, rc);
    if (rc) shutdown.phase = FAILED;
}

static void complete_suspend_callbacks(int initial) {
#ifdef NATIVE_SERVICES
    if (initial) native_services_suspend(4);
#endif
    for (int i = PARTICIPANT_COUNT - 1; i >= 0; --i) {
        if (participants[i].initial != initial) continue;
        shutdown.suspend[i](4);
        fprintf(stderr, "[shutdown] callback returned %s\n", participants[i].symbol);
    }
    shutdown.phase = initial ? WAITING_FOR_USER : WAITING_FOR_SUSPEND;
    complete_phase(initial ? OFF_COMPLETE : USER_SUSPEND_COMPLETE, initial ? 2 : 1);
}

static int wait_for_ui_quiescence(void) {
    struct timespec deadline;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0) return 0;
    deadline.tv_sec += UI_QUIESCE_TIMEOUT_S;
    struct timespec now;
    do {
        if (shutdown.quiesce_ui()) return 1;
        usleep(UI_QUIESCE_POLL_US);
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    } while (now.tv_sec < deadline.tv_sec ||
             (now.tv_sec == deadline.tv_sec && now.tv_nsec < deadline.tv_nsec));
    return 0;
}

static void enter_suspend(void) {
    shutdown.phase = FAILED;
    int fd = open("/sys/power/state", O_WRONLY | O_SYNC);
    if (fd < 0) {
        perror("[shutdown] open /sys/power/state");
        return;
    }
    if (!verified_guard(GUARD_OFF_POLLS)) {
        fprintf(stderr, "[shutdown] guard admission failed before native suspend\n");
        close(fd);
        return;
    }
    fprintf(stderr, "[shutdown] entering guarded native mem suspend\n");
    ssize_t written = write(fd, "mem", 3);
    close(fd);
    fprintf(stderr, "[shutdown] native suspend unexpectedly returned %ld\n", (long)written);
}

void native_shutdown_service(shutdown_receive_fn receive, shutdown_release_fn release) {
    unsigned *message = NULL;
    if (__sync_val_compare_and_swap(&appfw_cancel_phase, 0, 0) == CANCEL_ACKNOWLEDGED &&
        native_shutdown_verified_return())
        __sync_bool_compare_and_swap(&appfw_cancel_phase, CANCEL_ACKNOWLEDGED, CANCEL_IDLE);
    if (receive(LAUNCHER_QUEUE, (void **)&message, 1000) || !message) return;

    const unsigned opcode = message[0];
    const unsigned source = message[-1];
    unsigned factor = 0, type = 0, next_boot = 0;
    uint16_t member = 0;
    if (opcode == INACT && source == LAUNCHER_QUEUE) {
        factor = message[1];
        type = message[2];
        next_boot = message[3];
    } else if (opcode == INACT_COMPLETE) {
        memcpy(&member, (const char *)message + 4, sizeof member);
    }
    release(LAUNCHER_QUEUE, message);

    if (opcode == INACT_COMPLETE && shutdown.phase == WAITING_FOR_INACT) {
        if (member == 0xf8) shutdown.inact_complete |= 1;
        if (member == 0x102) shutdown.inact_complete |= 2;
        fprintf(stderr, "[shutdown] native inact completion %#x\n", member);
        if (shutdown.inact_complete == 3) {
            shutdown.phase = WAITING_FOR_INITIAL;
            complete_phase(OFF_COMPLETE, 1);
        }
    } else if (opcode == INACT && source == LAUNCHER_QUEUE && shutdown.phase == ACTIVE) {
        const int admitted = type == WARM_OFF ? factor == MECHANICAL_OFF || factor == SETTING_RESET_OFF ||
                                                (factor == 8 && next_boot == 33)
                                              : type == COLD_OFF && factor == PROTECTIVE_OFF;
        __sync_lock_test_and_set(&appfw_cancel_enabled, 0);
        if (!admitted || !verified_guard(GUARD_OFF_POLLS)) {
            fprintf(stderr, "[shutdown] unsupported or unguarded off request %u/%u\n", factor, type);
            shutdown.phase = FAILED;
            if (factor == MECHANICAL_OFF && type == WARM_OFF)
                __sync_lock_test_and_set(&mechanical_refused, 1);
            return;
        }
        fprintf(stderr, "[shutdown] native off request %u/%u/%u\n", factor, type, next_boot);
        if (shutdown.quiesce_ui) {
            const int quiet = wait_for_ui_quiescence();
            // The views that closed with the UI can still be writing a row: wait for the clean guard as above.
            if (!quiet || !verified_guard(GUARD_OFF_POLLS)) {
                fprintf(stderr, "[shutdown] refused after UI quiesce request (%s)\n",
                        quiet ? "guard admission lost" : "UI still active at deadline");
                shutdown.phase = FAILED;
                if (factor == MECHANICAL_OFF)
                    __sync_lock_test_and_set(&mechanical_refused, 1);
                return;
            }
            fprintf(stderr, "[shutdown] replacement UI quiescent\n");
        }
        shutdown.phase = WAITING_FOR_INACT;
        shutdown.media_inact(4);
        shutdown.camera_inact();
    } else if (opcode == INITIAL_SUSPEND && source == LAUNCHER_QUEUE && shutdown.phase == WAITING_FOR_INITIAL) {
        complete_suspend_callbacks(1);
    } else if (opcode == USER_SUSPEND && source == LAUNCHER_QUEUE && shutdown.phase == WAITING_FOR_USER) {
        complete_suspend_callbacks(0);
    } else if (opcode == ENTER_SUSPEND && source == LAUNCHER_QUEUE && shutdown.phase == WAITING_FOR_SUSPEND) {
        enter_suspend();
    }
}
