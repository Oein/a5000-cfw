/* regpeek — VPH/MMIO 32비트 레지스터 /dev/mem peek/poke (디버그/RE 도구).
 * 사용: regpeek <phys_hex> [writeval_hex] [repeat_ms count]
 *   읽기:    regpeek 0xF3441320
 *   쓰기:    regpeek 0xF3441320 0x9ac00000
 *   반복쓰기: regpeek 0xF3441320 0x9ac00000 33 300   (33ms 간격 300회 = ~10s, 연속 latch 테스트)
 * 벽돌0: RAM-only(레지스터는 휘발, 재부팅 원복). ch53 start-addr=0xF3441320 (panel-routing 0003).
 */
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: regpeek <phys> [writeval] [repeat_ms count]\n"); return 2; }
    unsigned long phys = strtoul(argv[1], 0, 0);
    unsigned long page = phys & ~0xfffUL, off = phys & 0xfff;
    int fd = open("/dev/mem", O_RDWR);
    if (fd < 0) { perror("open /dev/mem"); return 1; }
    volatile unsigned char *m = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, page);
    if (m == MAP_FAILED) { perror("mmap"); close(fd); return 1; }
    volatile unsigned *r = (volatile unsigned *)(m + off);
    printf("[0x%lx] = 0x%08x\n", phys, *r);
    if (argc >= 3) {
        unsigned v = (unsigned)strtoul(argv[2], 0, 0);
        if (argc >= 5) {                         /* 반복 쓰기(연속 latch) */
            int ms = atoi(argv[3]), n = atoi(argv[4]), i;
            for (i = 0; i < n; i++) { *r = v; __sync_synchronize(); usleep(ms * 1000); }
            printf("repeated write 0x%08x x%d (every %dms) -> readback 0x%08x\n", v, n, ms, *r);
        } else {
            *r = v; __sync_synchronize();
            printf("wrote 0x%08x -> readback 0x%08x\n", v, *r);
        }
    }
    munmap((void *)m, 0x1000);
    close(fd);
    return 0;
}
