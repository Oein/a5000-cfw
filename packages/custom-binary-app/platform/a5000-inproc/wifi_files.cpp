// libNetService takes the registered access points from /android/data/misc/wifi/wpa_supplicant.conf and Backup
// 0x013E0002/3 only adds details. It rewrites both when one is registered. Without the file the list is empty
// and the next registration drops every other entry; without the template in /android/system it cannot write
// the file. The im.elf-free host has a tmpfs on /android and no Android partitions, so the files are copied:
// the list from the card (saved here in an earlier session) or from the camera's own partition, read-only.
#include "wifi_files.h"
#include "uicore/log.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

namespace a5kinproc {
namespace {
const char *const LIST = "/android/data/misc/wifi/wpa_supplicant.conf";
const char *const TEMPLATE = "/android/system/etc/wifi/wpa_supplicant.conf";
const char *const CARD = "/android/mnt/sdcard/A5K/WPA.CNF";          // LAUNCH.SH keeps the same file (connectivity/0009)
const char *const CARD_TMP = "/android/mnt/sdcard/A5K/WPA.TMP";
const char *const MNT = "/android/a5k/mnt";
enum { MAX_FILE = 16384 };
char g_buf[MAX_FILE + 1];
int  g_len = 0;                 // what the card holds
bool g_ours = false;            // the files are our copies, not the Android partitions

int load(const char *path, char *buf) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int n = 0;
    for (ssize_t r; n < MAX_FILE && (r = read(fd, buf + n, MAX_FILE - n)) > 0;) n += r;
    close(fd);
    buf[n] = 0;
    return n > 0 && n < MAX_FILE && strstr(buf, "ctrl_interface=") ? n : -1;
}
bool store(const char *path, const char *buf, int n) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0660);
    if (fd < 0) return false;
    bool ok = write(fd, buf, n) == n;
    ok = fsync(fd) == 0 && ok;
    return close(fd) == 0 && ok;
}
void makeDirs(const char *file) {
    char p[96];
    snprintf(p, sizeof p, "%s", file);
    for (char *s = strchr(p + 1, '/'); s; s = strchr(s + 1, '/')) { *s = 0; mkdir(p, 0771); *s = '/'; }
}
bool copy(const char *from, const char *to) {
    static char b[MAX_FILE + 1];
    const int n = load(from, b);
    if (n < 0) return false;
    makeDirs(to);
    if (!store(to, b, n)) return false;
    chown(to, 1000, 1010);
    chmod(to, 0660);
    return true;
}
bool mounted(const char *dev, const char *type) {
    mkdir(MNT, 0700);
    if (mount(dev, MNT, type, MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, "") == 0) return true;
    uicore::logf("wifi-files: cannot read %s (errno %d)", dev, errno);
    return false;
}
} // namespace

void wifiFilesPrepare() {
    if (access(TEMPLATE, F_OK) == 0) return;                // done, or Android's own partitions are mounted
    g_ours = true;
    if (mounted("/dev/dnflasha16", "ext2")) {
        const bool ok = copy("/android/a5k/mnt/etc/wifi/wpa_supplicant.conf", TEMPLATE) &
                        copy("/android/a5k/mnt/etc/wifi/wpa_supplicant_p2p.conf", "/android/system/etc/wifi/wpa_supplicant_p2p.conf");
        umount(MNT);
        uicore::logf("wifi-files: templates %s", ok ? "copied" : "missing");
    }
    const bool card = copy(CARD, LIST) || copy(CARD_TMP, LIST);  // the power went off between two names
    bool ok = card;
    if (mounted("/dev/nflasha17", "vfat")) {
        if (!ok) ok = copy("/android/a5k/mnt/misc/wifi/wpa_supplicant.conf", LIST);
        copy("/android/a5k/mnt/misc/wifi/wpa_supplicant_p2p.conf", "/android/data/misc/wifi/wpa_supplicant_p2p.conf");
        umount(MNT);
    }
    g_len = card ? load(LIST, g_buf) : 0;
    uicore::logf("wifi-files: access point list %s (%s)", ok ? "copied" : "missing", card ? "card" : "camera");
}

void wifiFilesReset() {
    wifiFilesPrepare();
    if (!g_ours) return;                                    // the camera removes its own files (Backup 0x013E0011)
    unlink(LIST);
    unlink("/android/data/misc/wifi/wpa_supplicant_p2p.conf");
    wifiFilesSave();
}

void wifiFilesSave() {
    static char now[MAX_FILE + 1];
    if (!g_ours) return;
    int n = load(LIST, now);
    if (n < 0) n = load(TEMPLATE, now);                     // a network reset removed the list: an empty one stays empty
    if (n < 0 || (n == g_len && !memcmp(now, g_buf, n))) return;
    mkdir("/android/mnt/sdcard/A5K", 0777);
    bool ok = store(CARD_TMP, now, n);
    if (ok) {                                               // the camera's card driver does not replace a file
        unlink(CARD);
        ok = rename(CARD_TMP, CARD) == 0;
    }
    if (!ok) uicore::logf("wifi-files: card errno %d", errno);
    if (ok) { memcpy(g_buf, now, n + 1); g_len = n; }
    uicore::logf("wifi-files: access point list %s", ok ? "saved to the card" : "not saved to the card");
}

} // namespace a5kinproc
