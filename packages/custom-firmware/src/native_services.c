/* On-demand service modules for the im.elf-free host.
 *
 * Stock im.elf loads its modules from the table in libIMDB.so: some before appFw, others when a
 * module sends the sync command 0x940021 (load) or 0x940022 (unload) to queue 0x94016a. Native
 * views wait for the services they asked for, so a host that only acknowledges the request leaves
 * the wireless screens, Airplane Mode and MTP / PC Remote without their owner.
 * See docs/RE/boot/0039 and docs/RE/emulator/RE_USERLAND_SUBCPU.md §1.3.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "native_services.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* One 44-byte row of the stock table. */
struct imdb_row {
    uint32_t type, target, flag;
    uint16_t member, provider;
    const char *file, *init, *exit, *suspend, *resume, *inact, *act;
};
typedef char row_is_44_bytes[sizeof(struct imdb_row) == 44 ? 1 : -1];

enum {
    ROW_END = 0x28,
    ROW_MODULE = 0x10000001,
    ROW_LIBRARY = 0x20000001,
    ROW_LIBRARY_LAST = 0x20000003,
    ROW_COMMAND = 0x40000001,
    TARGET_DEFAULT = 1,
    /* Results of the stock loader. */
    ERR_LOAD = -1, ERR_SYMBOL = -2, ERR_MEMORY = -3, ERR_UNKNOWN = -4, ERR_NOT_LOADED = -9,
    ERR_COMMAND = -1018,
    MAX_SERVICES = 48, MAX_USERS = 16,
};

/* Started before appFw, in the order of the stock table. */
static const uint16_t startup[] = {
    0x14d, /* Airplane Mode */
    0x181, /* NFC */
    0x0a5, /* WLAN resource */
    0x13e, /* network service */
    0x147, /* network device info */
    0x15c, /* media access for the Android side */
};

/* Started once the UI holds the USB storage gate: stock loads the storage server for every
 * attachment, MTP included, and only the gate keeps it from exporting the mounted card. */
static const uint16_t usb_startup[] = {
    0x121, /* USB bus power */
    0x0e7, /* libusb */
    0x0ca, /* USB control */
    0x0c8, /* hot plug */
};
static const uint16_t usb_on_demand[] = {
    0x0df, 0x0cc,                      /* Mass Storage server and gadget module */
    0x0e0, 0x0e6, 0x0eb, 0x0e3, 0x16a, /* MTP server, PTP, still-image gadget, PC Remote */
    0x0e1, 0x0e2, 0x0e4, 0x10f, 0x164, /* vendor commands stock serves next to MTP */
};
static storage_gate_fn storage_gate;
static int usb_started;

/* Loaded when a native module asks. Everything else is refused, above all the firmware updaters
 * (0x4b, 0x11d) and the service and adjustment modules (0xdc, 0x157, 0x3d). */
static const uint16_t on_demand[] = {
    0x141, 0x15f, 0x171, 0x172, 0x176, 0x17c, 0x187, 0x188, 0x190, 0x191, /* network functions */
    0x17d, 0x128, 0x15b, /* lens communicator, camera saver, camera profile */
    0x7ed,               /* network.sh */
};

enum service_state { FREE, LOADING, LOADED, UNLOADING };

struct service {
    const struct imdb_row *row;
    enum service_state state;
    void *handle;
    struct { unsigned id; unsigned count; } user[MAX_USERS];
};

static struct service services[MAX_SERVICES];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const struct imdb_row *table;

static int listed(const uint16_t *list, size_t count, unsigned member) {
    for (size_t i = 0; i < count; ++i)
        if (list[i] == member) return 1;
    return 0;
}
#define LISTED(list, member) listed(list, sizeof list / sizeof *list, member)

static const struct imdb_row *find_row(unsigned member) {
    if (!table) {
        void *lib = dlopen("/usr/lib/libIMDB.so", RTLD_LAZY | RTLD_GLOBAL);
        const struct imdb_row *(*entries)(void) =
            lib ? (const struct imdb_row *(*)(void))dlsym(lib, "IMDB_get_entries") : NULL;
        if (!entries) {
            fprintf(stderr, "[service] stock module table unavailable\n");
            return NULL;
        }
        table = entries();
    }
    for (const struct imdb_row *row = table; row && row->type != ROW_END; ++row)
        if (row->member == member && (row->flag & TARGET_DEFAULT) && row->type > 0x10000000)
            return row;
    return NULL;
}

static int text(const char *value) { return value && *value && strcmp(value, "-") != 0; }

static int insert_module(const char *path, const char *parameters) {
    int fd = open(path, O_RDONLY);
    struct stat info;
    if (fd < 0) return ERR_LOAD;
    void *image = NULL;
    int rc = ERR_LOAD;
    if (fstat(fd, &info) == 0 && info.st_size > 0 && (image = malloc(info.st_size))) {
        off_t have = 0;
        ssize_t got;
        while (have < info.st_size && (got = read(fd, (char *)image + have, info.st_size - have)) > 0)
            have += got;
        if (have == info.st_size &&
            (syscall(SYS_init_module, image, (unsigned long)have, parameters ? parameters : "") == 0 ||
             errno == EEXIST))
            rc = 0;
    }
    free(image);
    close(fd);
    return rc;
}

/* Stock hands these to bootin. The child must not keep the engine's device handles open. */
static int run_command(const char *file, const char *argument) {
    pid_t child = fork();
    if (child < 0) return ERR_COMMAND;
    if (child == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        for (int fd = 3; fd < 1024; ++fd) close(fd);
        execl("/bin/sh", "sh", file, text(argument) ? argument : (char *)NULL, (char *)NULL);
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) return ERR_COMMAND;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : ERR_COMMAND;
}

static int start_service(const struct imdb_row *row, void **handle) {
    if (row->type == ROW_MODULE) return insert_module(row->file, row->init);
    if (row->type == ROW_COMMAND) return run_command(row->file, row->init);
    if (row->type < ROW_LIBRARY || row->type > ROW_LIBRARY_LAST) return ERR_UNKNOWN;
    /* Rows with a provider live inside libObj. */
    void *lib = dlopen(row->provider ? "/usr/lib/libObj.so" : row->file, RTLD_LAZY | RTLD_GLOBAL);
    if (!lib) {
        fprintf(stderr, "[service] %s\n", dlerror());
        return ERR_LOAD;
    }
    if (text(row->init)) {
        void (*init)(void) = (void (*)(void))dlsym(lib, row->init);
        if (!init) {
            dlclose(lib);
            return ERR_SYMBOL;
        }
        init();
    }
    *handle = lib;
    return 0;
}

static void stop_service(const struct service *service) {
    const struct imdb_row *row = service->row;
    if (row->type == ROW_MODULE) {
        if (text(row->exit)) syscall(SYS_delete_module, row->exit, O_NONBLOCK);
        return;
    }
    if (!service->handle) return;
    if (text(row->exit)) {
        void (*leave)(int) = (void (*)(int))dlsym(service->handle, row->exit);
        if (leave) leave(0);
    }
    dlclose(service->handle);
}

static struct service *find_service(const struct imdb_row *row) {
    for (int i = 0; i < MAX_SERVICES; ++i)
        if (services[i].state != FREE && services[i].row == row) return &services[i];
    return NULL;
}

static int add_user(struct service *service, unsigned user) {
    int empty = -1;
    for (int i = 0; i < MAX_USERS; ++i) {
        if (service->user[i].count && service->user[i].id == user) {
            ++service->user[i].count;
            return 0;
        }
        if (!service->user[i].count && empty < 0) empty = i;
    }
    if (empty < 0) return ERR_MEMORY;
    service->user[empty].id = user;
    service->user[empty].count = 1;
    return 0;
}

/* A service may load others from its init, so the lock is never held across a stock call. */
static int load(const struct imdb_row *row, unsigned user) {
    pthread_mutex_lock(&lock);
    struct service *service;
    while ((service = find_service(row)) && service->state != LOADED) {
        pthread_mutex_unlock(&lock);
        usleep(1000);
        pthread_mutex_lock(&lock);
    }
    if (service) {
        int rc = add_user(service, user);
        pthread_mutex_unlock(&lock);
        return rc;
    }
    for (int i = 0; i < MAX_SERVICES && !service; ++i)
        if (services[i].state == FREE) service = &services[i];
    if (!service) {
        pthread_mutex_unlock(&lock);
        return ERR_MEMORY;
    }
    memset(service, 0, sizeof *service);
    service->row = row;
    service->state = LOADING;
    add_user(service, user);
    pthread_mutex_unlock(&lock);

    void *handle = NULL;
    int rc = start_service(row, &handle);

    pthread_mutex_lock(&lock);
    service->handle = handle;
    service->state = rc ? FREE : LOADED;
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "[service] load %#x %s = %d\n", row->member, row->file, rc);
    return rc;
}

static int allowed(unsigned member) {
    if (LISTED(on_demand, member) || LISTED(startup, member)) return 1;
    return (LISTED(usb_on_demand, member) || LISTED(usb_startup, member)) &&
           storage_gate && storage_gate();
}

int native_services_load(unsigned member, unsigned user) {
    const struct imdb_row *row = allowed(member) ? find_row(member) : NULL;
    if (!row) {
        fprintf(stderr, "[service] refused %#x\n", member);
        return ERR_UNKNOWN;
    }
    return load(row, user);
}

int native_services_unload(unsigned member, unsigned user) {
    const struct imdb_row *row = find_row(member);
    if (!row) return ERR_UNKNOWN;
    pthread_mutex_lock(&lock);
    struct service *service;
    while ((service = find_service(row)) && service->state != LOADED) {
        pthread_mutex_unlock(&lock);
        usleep(1000);
        pthread_mutex_lock(&lock);
    }
    int known = 0;
    unsigned left = 0;
    for (int i = 0; service && i < MAX_USERS; ++i) {
        if (service->user[i].count && service->user[i].id == user) {
            --service->user[i].count;
            known = 1;
        }
        left += service->user[i].count;
    }
    if (!known || left) {
        pthread_mutex_unlock(&lock);
        return known ? 0 : ERR_NOT_LOADED;
    }
    service->state = UNLOADING;
    pthread_mutex_unlock(&lock);

    stop_service(service);

    pthread_mutex_lock(&lock);
    service->state = FREE;
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "[service] unload %#x\n", member);
    return 0;
}

static int start_list(const uint16_t *list, size_t count) {
    int started = 0;
    for (size_t i = 0; i < count; ++i) {
        const struct imdb_row *row = find_row(list[i]);
        if (row && load(row, 0x94) == 0) ++started;
        else fprintf(stderr, "[service] startup %#x unavailable\n", list[i]);
    }
    return started;
}

int native_services_start(void) { return start_list(startup, sizeof startup / sizeof *startup); }

void native_services_set_storage_gate(storage_gate_fn gate) { storage_gate = gate; }

void native_services_poll_usb(void) {
    if (usb_started || !storage_gate || !storage_gate()) return;
    usb_started = 1;
    fprintf(stderr, "[service] storage gate held, %d USB services\n",
            start_list(usb_startup, sizeof usb_startup / sizeof *usb_startup));
}

static void suspend_list(const uint16_t *list, size_t count, int mode) {
    for (size_t i = count; i-- > 0;) {
        const struct imdb_row *row = find_row(list[i]);
        pthread_mutex_lock(&lock);
        struct service *service = row ? find_service(row) : NULL;
        void *handle = service && service->state == LOADED ? service->handle : NULL;
        pthread_mutex_unlock(&lock);
        if (!handle || !text(row->suspend)) continue;
        void (*suspend)(int) = (void (*)(int))dlsym(handle, row->suspend);
        if (!suspend) continue;
        fprintf(stderr, "[shutdown] callback %s\n", row->suspend);
        suspend(mode);
        fprintf(stderr, "[shutdown] callback returned %s\n", row->suspend);
    }
}

void native_services_suspend(int mode) {
    suspend_list(startup, sizeof startup / sizeof *startup, mode);
    suspend_list(usb_startup, sizeof usb_startup / sizeof *usb_startup, mode);
}
