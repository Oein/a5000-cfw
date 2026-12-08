/* loop_attach — attach a loop device to a backing file at a byte offset, or
 * detach it. BusyBox 1.13.4 on the a5000 has `mount -o loop` but no losetup
 * and no way to pass an offset, which emuNAND needs to attach an image file
 * that sits inside a FAT/exFAT SD at a nonzero first-LBA (docs/RE/boot/0006).
 *
 * Build: arm-linux-gnueabi (a5k-cross). Static freestanding of libc syscalls.
 * Usage:
 *   loop_attach <loopdev> <file> <offset_bytes> [sizelimit_bytes] [ro|rw]
 *   loop_attach -d <loopdev>
 * Exit: 0 ok, 1 usage, 2 ioctl/open error. Reversible: -d restores the node.
 *
 * NOTE: emulator/offline tool. It writes nothing to the camera's flash; it
 * only wires a RAM loop node to an existing file. Never run on hardware
 * without the owner present (CLAUDE.md s1).
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <linux/loop.h>

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "-d") == 0) {
        int ld = open(argv[2], O_RDONLY);
        if (ld < 0) { perror("open loop"); return 2; }
        if (ioctl(ld, LOOP_CLR_FD, 0) < 0) { perror("LOOP_CLR_FD"); return 2; }
        close(ld);
        printf("detached %s\n", argv[2]);
        return 0;
    }
    if (argc < 4) {
        fprintf(stderr,
            "usage: %s <loopdev> <file> <offset> [sizelimit] [ro|rw]\n"
            "       %s -d <loopdev>\n", argv[0], argv[0]);
        return 1;
    }
    const char *loopdev = argv[1], *file = argv[2];
    unsigned long long off = strtoull(argv[3], 0, 0);
    unsigned long long szlim = argc >= 5 ? strtoull(argv[4], 0, 0) : 0;
    int rw = (argc >= 6 && strcmp(argv[5], "rw") == 0);

    int ffd = open(file, rw ? O_RDWR : O_RDONLY);
    if (ffd < 0) { perror("open file"); return 2; }
    int ld = open(loopdev, rw ? O_RDWR : O_RDONLY);
    if (ld < 0) { perror("open loop"); close(ffd); return 2; }
    if (ioctl(ld, LOOP_SET_FD, ffd) < 0) { perror("LOOP_SET_FD"); return 2; }

    struct loop_info64 info;
    memset(&info, 0, sizeof(info));
    info.lo_offset = off;
    info.lo_sizelimit = szlim;
    if (!rw) info.lo_flags |= LO_FLAGS_READ_ONLY;
    strncpy((char *)info.lo_file_name, file, LO_NAME_SIZE - 1);
    if (ioctl(ld, LOOP_SET_STATUS64, &info) < 0) {
        perror("LOOP_SET_STATUS64");
        ioctl(ld, LOOP_CLR_FD, 0);
        return 2;
    }
    close(ffd);
    close(ld);
    printf("attached %s -> %s offset=%llu sizelimit=%llu %s\n",
           loopdev, file, off, szlim, rw ? "rw" : "ro");
    return 0;
}
