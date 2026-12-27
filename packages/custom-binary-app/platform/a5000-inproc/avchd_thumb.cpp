// AVCHD clip -> its picture in AVF_INFO/AVIN0001.INT. The rule and the checks are docs/RE/playback/0008 s1 and s6:
//   INDEX.BDM  playlist number P -> name of the .MPL
//   nnnnn.MPL  play item of the clip -> number K of the chapter mark that points to it
//   .INP       playlist folder -> child P (the playlist) -> list entry K (the clip) -> slot number
//   .INT       slot -> u32 length + JPEG
// The index holds no clip name, and a slot keeps the picture of a deleted clip, so every check must hold;
// if one fails there is no picture. All numbers are big-endian.
#include "avchd_thumb.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <set>

void (*a5kinproc::avchdStep)() = 0;
int (*a5kinproc::avchdCancel)() = 0;

namespace {

bool cancelled() { return a5kinproc::avchdCancel && a5kinproc::avchdCancel(); }

typedef unsigned char u8;
typedef unsigned int u32;

u32 be16(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

struct File {
    int fd;
    u32 size;
    File(const char *card, const char *dir, const char *name) : fd(-1), size(0) {
        char p[320];
        if (cancelled() || snprintf(p, sizeof p, "%s/%s/%s", card, dir, name) >= (int)sizeof p) return;
        fd = open(p, O_RDONLY);
        struct stat st;
        if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < 0x40000000) size = (u32)st.st_size;
    }
    ~File() { if (fd >= 0) close(fd); }
    bool get(u32 off, void *b, u32 n) const {
        return fd >= 0 && n <= size && off <= size - n && !cancelled() &&
               pread(fd, b, n, (off_t)off) == (ssize_t)n;
    }
    bool g16(u32 off, u32 *v) const { u8 b[2]; if (!get(off, b, 2)) return false; *v = be16(b); return true; }
    bool g32(u32 off, u32 *v) const { u8 b[4]; if (!get(off, b, 4)) return false; *v = be32(b); return true; }
private:
    File(const File &);
    File &operator=(const File &);
};

// One entry of the .INP file: a chain of 0x80-byte units whose data areas are joined.
enum { UNIT = 0x80, HEAD = 14, DATA = UNIT - HEAD, MAX_CHAIN = 512 };
struct Entry {
    const File &f;
    u32 first, base;
    u8 u0[UNIT];
    u8 cur[UNIT];
    u32 at;                                                 // chain position of cur
    bool ok;
    Entry(const File &file, u32 unit) : f(file), first(unit), base(0), at(0), ok(false) {
        ok = unit && unit < 0x100000 && f.g32(0, &base) && base >= UNIT && base <= 0x100000 && load(unit) && (cur[0] & 3) == 1;
        memcpy(u0, cur, UNIT);
    }
    bool load(u32 unit) { return unit && unit < 0x1000000 && f.get(base + (unit - 1) * UNIT, cur, UNIT); }
    bool data(u32 off, u8 *b, u32 n) {
        while (n) {
            u32 want = off / DATA, in = off % DATA, k = DATA - in < n ? DATA - in : n;
            if (want > MAX_CHAIN) return false;
            if (want < at) { memcpy(cur, u0, UNIT); at = 0; }
            while (at < want) { if (!load(be32(cur + 10)) || (cur[0] & 3) != 2) return false; at++; }
            memcpy(b, cur + HEAD + in, k);
            off += k; b += k; n -= k;
        }
        return true;
    }
    u32 type() const { return be16(u0 + HEAD + 8); }
    u32 code() const { return be16(u0 + HEAD + 14); }

    // Number of unit numbers in the properties `id` (of a child kind when kind >= 0); *unit = the k-th one.
    int list(u32 props, u32 id, int kind, u32 k, u32 *unit) {
        u8 h[8];
        u32 end = be32(u0 + HEAD + 4) + 4, n = 0;
        *unit = 0;
        if (!ok || end > MAX_CHAIN * DATA) return -1;
        for (u32 o = props; o + 6 <= end;) {
            if (!data(o, h, 6)) return -1;
            u32 len = be32(h), skip = kind >= 0 ? 8 : 6;
            if (len < 6 || len > end - o) break;
            if (be16(h + 4) == id && len >= skip && (kind < 0 || (data(o + 6, h + 6, 2) && h[6] == kind))) {
                u32 c = (len - skip) / 4;
                if (k >= n && k - n < c) { u8 v[4]; if (!data(o + skip + (k - n) * 4, v, 4)) return -1; *unit = be32(v); }
                n += c;
            }
            o += len;
        }
        return (int)n;
    }
private:
    Entry(const Entry &);
    Entry &operator=(const Entry &);
};

// INDEX.BDM: name of the P-th real playlist. 1 = found, 0 = no more, -1 = unreadable.
int playlistName(const File &bdm, u32 p, char *name) {
    u32 ext, rel, b, t, n, count;
    u8 e[10];
    if (!bdm.g32(12, &ext) || !ext || !bdm.g32(ext + 4, &rel)) return -1;
    b = ext + rel;
    if (b < ext || !bdm.get(b, e, 4) || memcmp(e, "IDEX", 4) || !bdm.g32(b + 8, &t)) return -1;
    t += b + 4;
    for (int i = 0; i < 2; i++) { if (!bdm.g32(t, &n) || n > bdm.size) return -1; t += 4 + n; }
    if (!bdm.g16(t, &count)) return -1;
    t += 2;
    for (u32 i = 0; i < count; i++, t += 10) {
        if (!bdm.get(t, e, 10)) return -1;
        if (e[5] != 1 || p--) continue;
        for (int k = 0; k < 5; k++) if (!isdigit(e[k])) return -1;
        memcpy(name, e, 5); strcpy(name + 5, ".MPL");
        return 1;
    }
    return 0;
}

// The clip in one playlist: chapter mark number, number of marks, and its length in ms (0 = not comparable).
bool findClip(const File &mpl, const char *clip, u32 *mark, u32 *marks, u32 *ms) {
    u32 l, m, n, len, item = ~0u, nextItem = ~0u, in = 0, out = 0;
    u8 b[22];
    if (!mpl.g32(8, &l) || !mpl.g32(12, &m) || !mpl.g16(l + 6, &n)) return false;
    u32 o = l + 10;
    for (u32 i = 0; i < n && item == ~0u; i++) {
        if (!mpl.get(o, b, sizeof b)) return false;
        len = be16(b);
        if (!memcmp(b + 2, clip, 5) && !memcmp(b + 7, "M2TS", 4)) { item = i; in = be32(b + 14); out = be32(b + 18); }
        o += 2 + len;
    }
    if (item == ~0u || !mpl.g16(m + 4, marks)) return false;
    bool found = false;
    for (u32 i = 0; i < *marks; i++) {                      // the last mark at or before the clip
        u32 it;
        if (!mpl.g16(m + 6 + i * 14 + 2, &it)) return false;
        if (it <= item) { *mark = i; found = true; nextItem = ~0u; }
        else if (nextItem == ~0u) nextItem = it;
    }
    if (nextItem == ~0u) nextItem = n;
    *ms = nextItem == item + 1 && out > in ? (out - in) / 45 : 0;
    u32 own;
    if (found && mpl.g16(m + 6 + *mark * 14 + 2, &own) && own != item) *ms = 0;       // a later part of a long recording
    return found;
}

// Date playback merges folder fragments from the same day. The clip's recording
// timestamp is in the first unit of its index entry (playback/0008).
bool clipPosition(const File &inp, const Entry &clip, int *group, int *item) {
    const u32 time = be32(clip.u0 + HEAD + 16), day = time / 86400;
    const u32 parent = be32(clip.u0 + HEAD + 10);
    Entry folder(inp, parent);
    Entry avchd(inp, folder.ok ? be32(folder.u0 + HEAD + 10) : 0);
    if (!time || !avchd.ok || avchd.type() != 2 || avchd.code() != 0x103) return false;
    std::set<u32> earlierDays;
    bool found = false;
    *item = 1;
    u32 folderUnit;
    int folders = avchd.list(24, 0x101, 2, 0, &folderUnit);
    if (folders <= 0) return false;
    for (int f = 0; f < folders; ++f) {
        if (avchd.list(24, 0x101, 2, f, &folderUnit) != folders) return false;
        Entry dates(inp, folderUnit);
        if (!dates.ok || dates.type() != 2) return false;
        u32 unit;
        int clips = dates.list(24, 0x101, 0x12, 0, &unit);
        if (clips < 0) return false;
        for (int j = 0; j < clips; ++j) {
            if (dates.list(24, 0x101, 0x12, j, &unit) != clips) return false;
            Entry other(inp, unit);
            if (!other.ok || (other.type() & 0xff) != 0x12) return false;
            if (a5kinproc::avchdStep) a5kinproc::avchdStep();
            if (unit == clip.first) { found = true; continue; }
            u32 otherTime = be32(other.u0 + HEAD + 16), otherDay = otherTime / 86400;
            if (!otherTime || otherTime == time) return false;
            if (otherDay < day) earlierDays.insert(otherDay);
            if (otherDay == day && otherTime < time) ++*item;
        }
    }
    *group = (int)earlierDays.size() + 1;
    return found;
}

}  // namespace

// The Sony extension of a playlist: "PLEX", then at +8 the distance to its mark table: u32 length, u16 count and
// 66 bytes for each chapter mark. Byte 7 of an entry is 1 while the clip is protected.
bool a5kinproc::avchdProtected(const char *mts) {
    enum { MARK = 66, FLAG = 7 };
    const char *s = strstr(mts, "/STREAM/");
    char dir[256];
    if (!s || (size_t)(s - mts) + sizeof "/PLAYLIST" > sizeof dir) return false;
    snprintf(dir, sizeof dir, "%.*s/PLAYLIST", (int)(s - mts), mts);
    DIR *d = opendir(dir);
    if (!d) return false;
    bool locked = false, found = false;
    for (dirent *de; !found && (de = readdir(d));) {
        const char *dot = strrchr(de->d_name, '.');
        if (!dot || strcasecmp(dot, ".MPL")) continue;
        File mpl(dir, ".", de->d_name);
        u32 mark = 0, marks = 0, ms = 0, ext = 0, block = 0, table = 0, count = 0;
        u8 b[4], flag = 0;
        if (!findClip(mpl, s + 8, &mark, &marks, &ms)) continue;
        found = true;
        if (mpl.g32(16, &ext) && ext && mpl.g32(ext + 4, &block) && mpl.get(ext + block, b, 4) && !memcmp(b, "PLEX", 4) &&
            mpl.g32(ext + block + 8, &table) && mpl.g16(ext + block + table + 4, &count) && mark < count &&
            mpl.get(ext + block + table + 6 + mark * MARK + FLAG, &flag, 1)) locked = flag != 0;
    }
    closedir(d);
    return locked;
}

static int resolveClip(const char *mts, unsigned char *buf, int *group, int *item) {
    using a5kinproc::AVCHD_THUMB_MAX;
    static const char kStream[] = "/PRIVATE/AVCHD/BDMV/STREAM/";
    const char *s = strstr(mts, kStream);
    char card[256];
    if (!s || (size_t)(s - mts) >= sizeof card) return 0;
    memcpy(card, mts, (size_t)(s - mts)); card[s - mts] = 0;
    const char *clip = s + sizeof kStream - 1;
    for (int i = 0; i < 5; i++) if (!isdigit((unsigned char)clip[i])) return 0;
    if (clip[5] != '.') return 0;

    File bdm(card, "PRIVATE/AVCHD/BDMV", "INDEX.BDM"), inp(card, "AVF_INFO", "AVIN0001.INP");
    u32 folder = 0x5F6;                                     // the playlist folder on every card seen
    {
        Entry f(inp, folder);
        if (!f.ok || (f.type() & 0xFF) != 2 || f.code() != 0x81) {
            Entry root(inp, 2);
            folder = 0;
            u32 u;
            for (u32 k = 0; k < 64 && !folder && root.list(24, 0x101, 2, k, &u) > (int)k; k++) {
                Entry c(inp, u);
                if (c.ok && (c.type() & 0xFF) == 2 && c.code() == 0x81) folder = u;
            }
            if (!folder) return 0;
        }
    }
    for (u32 p = 0; p < 2000; p++) {
        char name[12];
        if (playlistName(bdm, p, name) != 1) return 0;
        u32 mark = 0, marks = 0, ms = 0, listUnit, clipUnit, back;
        File mpl(card, "PRIVATE/AVCHD/BDMV/PLAYLIST", name);
        bool here = findClip(mpl, clip, &mark, &marks, &ms);
        if (a5kinproc::avchdStep) a5kinproc::avchdStep();
        if (!here) continue;

        Entry fold(inp, folder);
        if (fold.list(24, 0x101, 0x11, p, &listUnit) <= (int)p) return 0;
        Entry list(inp, listUnit);
        if (!list.ok || (list.type() & 0xFF) != 0x11 || list.list(76, 0x102, -1, mark, &clipUnit) != (int)marks || !clipUnit) return 0;
        Entry c(inp, clipUnit);
        if (!c.ok || (c.type() & 0xFF) != 0x12 || c.list(76, 0x103, -1, 0, &back) < 1 || back != listUnit) return 0;
        u32 slot = be32(c.u0 + 1), dur = be32(c.u0 + HEAD + 32);
        if (!buf) return clipPosition(inp, c, group, item);
        if (!(c.u0[9] & 2) || !slot || slot > 0x10000) return 0;
        if (ms && (dur > ms + 2 || ms > dur + 2)) return 0;

        File pic(card, "AVF_INFO", "AVIN0001.INT");
        u32 off = (slot - 1) * AVCHD_THUMB_MAX, len;
        if (!pic.g32(off, &len) || len <= 8 || len > AVCHD_THUMB_MAX || !pic.get(off + 4, buf, len - 4)) return 0;
        return buf[0] == 0xFF && buf[1] == 0xD8 ? (int)len - 4 : 0;
    }
    return 0;
}


int a5kinproc::avchdThumb(const char *mts, unsigned char *buf) {
    return buf ? resolveClip(mts, buf, 0, 0) : 0;
}

bool a5kinproc::avchdPosition(const char *mts, int *group, int *item) {
    return resolveClip(mts, 0, group, item) != 0;
}
