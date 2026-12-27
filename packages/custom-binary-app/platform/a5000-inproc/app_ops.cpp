// The list is read from the camera's Android partitions, mounted read-only when Android itself has not mounted
// them. Starting an application needs Android: the im.elf-free host does not run it (docs/RE/boot/0039).
#include "app_ops.h"
#include "uicore/log.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace a5kinproc {
using uicore::AppCatalog;
using uicore::AppEntry;
using uicore::logf;

namespace {
const char *const MNT = "/android/a5k/mnt";
const char *const CHOICE = "/android/mnt/sdcard/A5K/NFC.CFG";
const char *const SMART_REMOTE = "com.sony.imaging.app.srctrl";     // the stock launcher's default for one touch

class Ops : public AppCatalog {
public:
    int list(AppEntry *out, int max) {
        int n = 0;
        bool read = scan("/android/system/app", "/dev/dnflasha16", "ext2", "/app", true, out, max, &n);
        read |= scan("/android/data/app", "/dev/nflasha17", "vfat", "/app", false, out, max, &n);
        logf("apps: %d found%s", n, read ? "" : ", storage not readable");
        return read ? n : -1;
    }
    bool canLaunch() { return access("/android/system/bin/am", X_OK) == 0 && access("/android/dev/socket/zygote", F_OK) == 0; }
    bool launch(const char *package) {
        if (!canLaunch() || strcmp(package, SMART_REMOTE)) return false;     // the only activity name known here
        const pid_t pid = fork();
        if (pid == 0) {
            execl("/usr/bin/chroot", "chroot", "/android", "/system/bin/am", "start", "-n",
                  "com.sony.imaging.app.srctrl/.SRCtrl", (char *)0);
            _exit(127);
        }
        return pid > 0;
    }
    bool oneTouch(char *package, int n) {
        snprintf(package, n, "%s", SMART_REMOTE);
        char b[72];
        const int fd = open(CHOICE, O_RDONLY);
        if (fd < 0) return false;
        const int r = ::read(fd, b, sizeof b - 1);
        close(fd);
        if (r <= 0) return false;
        b[r] = 0;
        snprintf(package, n, "%s", b);
        return true;
    }
    bool setOneTouch(const char *package) {
        mkdir("/android/mnt/sdcard/A5K", 0777);
        const int fd = open(CHOICE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return false;
        const int n = strlen(package);
        bool ok = write(fd, package, n) == n;
        ok = fsync(fd) == 0 && ok;
        ok = close(fd) == 0 && ok;
        char now[72];
        return ok && oneTouch(now, sizeof now) && !strcmp(now, package);
    }

private:
    static bool scan(const char *live, const char *dev, const char *type, const char *dir, bool system, AppEntry *out, int max, int *n) {
        if (DIR *d = opendir(live)) {                       // Android has it mounted
            const int before = *n;
            read(d, system, out, max, n);
            if (*n > before || access("/android/system/bin/am", F_OK) == 0) return true;
        }
        mkdir(MNT, 0700);
        if (mount(dev, MNT, type, MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, "") != 0) {
            logf("apps: cannot read %s (errno %d)", dev, errno);
            return false;
        }
        char path[64];
        snprintf(path, sizeof path, "%s%s", MNT, dir);
        if (DIR *d = opendir(path)) read(d, system, out, max, n);
        umount(MNT);
        return true;
    }
    // Of the system packages only Smart Remote is an application of the list; the others are services.
    static void read(DIR *d, bool system, AppEntry *out, int max, int *n) {
        while (dirent *e = readdir(d)) {
            const int len = strlen(e->d_name);
            if (*n >= max || len < 5 || strcasecmp(e->d_name + len - 4, ".apk")) continue;
            AppEntry &a = out[*n];
            if (system) {
                if (strcmp(e->d_name, "SmartRemote.apk")) continue;
                snprintf(a.package, sizeof a.package, "%s", SMART_REMOTE);
            } else {
                snprintf(a.package, sizeof a.package, "%.*s", len - 4, e->d_name);
                char *dash = strrchr(a.package, '-');       // com.example-1.apk
                if (dash && dash[1] >= '0' && dash[1] <= '9') *dash = 0;
            }
            a.builtIn = system;
            snprintf(a.name, sizeof a.name, "%s", strcmp(a.package, SMART_REMOTE) ? a.package : "스마트 리모컨");
            bool twice = false;
            for (int i = 0; i < *n; ++i) twice |= !strcmp(out[i].package, a.package);
            if (!twice) ++*n;
        }
        closedir(d);
    }
};
} // namespace

AppCatalog *appOps() { static Ops ops; return &ops; }

} // namespace a5kinproc
