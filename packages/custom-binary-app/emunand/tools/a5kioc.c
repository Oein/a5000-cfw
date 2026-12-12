/* a5kioc — issue one nand.ko 'n'-family ioctl on /dev/nflasha (emuNAND logical-ioctl guard test).
 *
 *   a5kioc info                 0x6e07 get_lblkinfo  (read-only)  -> {ret, n_lblk, lblk_size, unit}
 *   a5kioc devinfo              0x6e09 get_devinfo   (read-only)  -> 10 words
 *   a5kioc lerase <lblk>        0x6e08 logical erase of one logical block   {ret, lblk}
 *   a5kioc lerase_sct <sector>  0x6e0d logical erase of the block holding <sector>  {ret, sector}
 *   -d <dev> before the command selects another node (default /dev/nflasha).
 *
 * The two erase commands are DESTRUCTIVE if they are not rejected. They exist only to prove that
 * the emuNAND overlay guard rejects them (expected: rc=-1 errno=22) for targets inside the
 * overlaid partition. EMULATOR ONLY; never run an erase on a real camera.
 *
 * Build: arm-linux-gnueabi-gcc -O2 -Wall -static -march=armv7-a -o build/a5kioc tools/a5kioc.c */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *dev = "/dev/nflasha";
    unsigned int buf[16];
    unsigned long cmd; unsigned int a1; int fd, rc, i, nw = 0;
    if (argc >= 3 && !strcmp(argv[1], "-d")) { dev = argv[2]; argv += 2; argc -= 2; }
    if (argc < 2) goto usage;
    memset(buf, 0, sizeof(buf));
    if (!strcmp(argv[1], "info"))         { cmd = 0x6e07; nw = 4; }
    else if (!strcmp(argv[1], "devinfo")) { cmd = 0x6e09; nw = 10; }
    else if (!strcmp(argv[1], "lerase") && argc >= 3)     { cmd = 0x6e08; nw = 2; buf[1] = strtoul(argv[2], 0, 0); }
    else if (!strcmp(argv[1], "lerase_sct") && argc >= 3) { cmd = 0x6e0d; nw = 2; buf[1] = strtoul(argv[2], 0, 0); }
    else goto usage;
    a1 = buf[1];
    fd = open(dev, O_RDONLY);
    if (fd < 0) { printf("open %s: errno=%d (%s)\n", dev, errno, strerror(errno)); return 2; }
    errno = 0;
    rc = ioctl(fd, cmd, buf);
    printf("ioctl %s cmd=%#lx arg1=%u -> rc=%d errno=%d (%s)\n", dev, cmd, a1, rc,
           rc < 0 ? errno : 0, rc < 0 ? strerror(errno) : "ok");
    printf("struct:");
    for (i = 0; i < nw; i++) printf(" %u", buf[i]);
    printf("\n");
    close(fd);
    return rc < 0 ? 1 : 0;
usage:
    fprintf(stderr, "usage: a5kioc [-d dev] info | devinfo | lerase <lblk> | lerase_sct <sector>\n");
    return 2;
}
