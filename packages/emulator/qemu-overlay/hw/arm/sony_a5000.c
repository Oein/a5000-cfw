/*
 * Sony ILCE-5000 (a5000) — CXD90014 "BIONZ X" SoC machine model.
 *
 * Goal: run the unmodified official firmware (1.10) exactly like the
 * real camera.  Every address below was recovered from the firmware
 * itself; see emulator/docs/HARDWARE.md for provenance and status.
 *
 *   0x80000000  DDR, 512 MiB (kernel cmdline: mem=200M@0x80000000,
 *               mem=312M@0x8C800000)
 *   0xC0000000  on-chip memory, 16 MiB (SMP mailbox at +0x5000)
 *   0xF2000000  PL011 UART0 (ttyAM0, GIC 150)  +0x1000 UART1 (151)
 *               +0x2000 UART2 (152)
 *   0xF2402000  watchdog (CXD4115 channel, bit31 = reset)
 *   0xF2915000  system controller (chip id 0x500, reset request)
 *   0xF2403000  CXD4115 timer block (GIC 153..)
 *   0xF8000000  Cortex-A5 MPCore private region (SCU, GICC +0x100,
 *               global timer +0x200, private timers +0x600, GICD +0x1000)
 *   0xF8002000  L2C-310
 *
 * Kernel entry: raw Image at PA 0x80038000 (PAGE_OFFSET 0x40000000,
 * TEXT_OFFSET 0x38000), machine id 0xDA8 "ARM-CXD90014", ATAG boot.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "trace.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qemu/error-report.h"
#include "qemu/cutils.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "cpu.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/or-irq.h"
#include "hw/boards.h"
#include "hw/loader.h"
#include "hw/char/pl011.h"
#include "hw/clock.h"
#include "hw/qdev-clock.h"
#include "hw/cpu/a9mpcore.h"
#include "hw/misc/unimp.h"
#include "hw/arm/boot.h"
#include "hw/dma/cxd90014_aif.h"
#include "hw/display/cxd90014_vph.h"
#include "hw/sd/sdhci.h"
#include "hw/misc/cxd90014_adc.h"
#include "hw/misc/cxd90014_jog.h"
#include "hw/misc/cxd90014_lens.h"
#include "hw/misc/cxd90014_opd.h"
#include "hw/misc/cxd90014_lens.h"
#include "ui/input.h"
#include "hw/misc/cxd90014_sio.h"
#include "hw/misc/a5k_nfc.h"
#include "hw/qdev-properties.h"
#include "hw/qdev-properties-system.h"
#include "net/net.h"
#include "system/blockdev.h"
#include "system/block-backend.h"
#include "system/system.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/runstate.h"
#include "system/rtc.h"
#include "chardev/char.h"
#include "monitor/qdev.h"
#include "qom/object.h"

#define A5K_DDR_BASE        0x80000000ULL
#define A5K_DDR_SIZE        (512 * MiB)
#define A5K_KERNEL_ADDR     0x80038000ULL
#define A5K_INITRD_ADDR     0x80428000ULL
/* boot scratch inside memrsv 0x28000@0x80000000, clear of the MUMIN
 * hand-off (0x80000000+0x20000) and the wbimem page at 0x80021000 */
#define A5K_ATAG_ADDR       0x80024000ULL
#define A5K_STUB_ADDR       0x80025000ULL
#define A5K_STUB_ENTRY      26  /* word: ldr pc literal (kernel entry) */
#define A5K_STUB_TABLE      27  /* word: ITARGETSR table */
#define A5K_HANDOFF_RTC_LOST 0x800210E4ULL  /* docs/RE/emulator/RE_RTC.md section 2 */
/* hand-off page (wbimem=0x1000@0x80021000), docs/RE/emulator/RE_WARM_RESUME.md 1.2 */
#define A5K_HANDOFF_PAGE    0x80021000ULL
#define A5K_HANDOFF_SIZE    0x1000
#define A5K_HANDOFF_RESUME  0x80021054ULL   /* pm.resume= (resume vector) */
#define A5K_HANDOFF_SUS_ERR 0x80021060ULL   /* pm.sus_error= */
#define A5K_HOT_SP          0xC0020000u     /* HOT entry sp, see a5k_boot_reset */
/* SS (WBI snapshot) resume vector: nflasha5 header +0x0C =
 * cxd90014_cpu_resume_ssboot (0x800523BC); sets cxd90014_ssboot_stat = 4,
 * then falls through to cxd90014_cpu_resume (docs/RE/emulator/RE_WARM_RESUME.md 2.3) */
#define A5K_SSBOOT_RESUME   0x800523BCu
#define A5K_MACH_ID         0xDA8
#define A5K_PERIPH_BASE     0xF8000000ULL
#define A5K_L2C_BASE        0xF8002000ULL
#define A5K_UART_BASE       0xF2000000ULL
#define A5K_TIMER_BASE      0xF2403000ULL
#define A5K_NUM_IRQ         256

#define GIC_ID(n)           ((n) - 32)

/* Exact command line passed by the real bootloader (recovered from the
 * WBI RAM snapshot; byte-identical to the updater's /setting/kemco.txt).
 * "-M sony-a5000,console=ttyAM1|ttyAM0" swaps only the console=ttynull
 * token (see a5k_console_token); the Sony PL011 driver additionally needs
 * amba2.console=1 to emit anything.  Override completely with -append. */
static const char a5k_default_cmdline[] =
    "ramdisk_size=8192 rw noatime noalign lpj=1671168 "
    "heap_profile.records=0 dma_mapping.l2th=0x80000 "
    "snsc_workqueue.kipid=130 manage.irqd=129 softirq.sirqd=128 "
    "exception.reboot=1 softlockup_panic=0 softlockup_thresh=30 cfg.uart=5 "
    "wdt.timeout=500 warm.mode=2 warm.tmo=50000 warm.resume_drop=0 "
    "warm.boot_drop=0 warm.ignore_drop=1 basic.prof_path=/log/ssbi_prof.bin "
    "cfg.poff=0,10 error.led=0,0 page_alloc.minkb=256 console=ttynull "
    "xrstreq=1 wdt.mode=1 stack_usage=n cxd90014.bam=N ip=off "
    "cmpr.path=/system/sabin/ssboot.bin "
    "cmpr.path2=/system/sabin/ssboot_any.bin tmonitor.addr=0x82000000 "
    "tmonitor.size=0x500000 tmonitor.mask=0 rootfstype=ext2 root=/dev/ram0 "
    "init=/sbin/init initrd=0x80428000,8M pm.resume=0x80021054 "
    "pm.sus_error=0x80021060 wbi_memclr=0x800210e8 "
    "wbimem=0x1000@0x80021000 wbimem=0xE5000@0x82D90000 "
    "wbimem=0x8000@0x82EAE000 wbimem=0x500000@0x82FC0000 "
    "wbimem=0x30000@0x9EC00000 wbimem=0x80000@0x8C800000 "
    "wbimem=0x204E000@0x8D7A0000 wbimem=0x1E000@0x8FE3F000 "
    "wbimem=0x2000@0x8FE73000 wbimem=0xEC000@0x91883000 "
    "wbimem=0x200000@0x91E00000 cmpr.mem=0x8000@0x9A000000 "
    "warm.mem_dst=0xC00000@0x9B000000 warm.mem_work=0x600000@0x9C000000 "
    "wbi_cmpr.waddr=0x5D000000 wbi_cmpr.wsize=0x100000 wbi_cmpr.nbuf=12 "
    "boottime=0x20000@0x834C0000 klog.addr=0x834E0000 klog.size=0x20000 "
    "alog.addr=0x8345ffc0 alog.size=0x60040 alog.clock=cpu "
    "mem=200M@0x80000000@0 mem=312M@0x8C800000@2 "
    "memrsv=0x28000@0x80000000 memrsv=0x13A7000@0x82D90000 "
    "memrsv=0x13800000@0x8C800000";

#define TYPE_A5K_MACHINE MACHINE_TYPE_NAME("sony-a5000")
OBJECT_DECLARE_SIMPLE_TYPE(A5KMachineState, A5K_MACHINE)

struct A5KMachineState {
    MachineState parent;
    ARMCPU *cpu[4];
    hwaddr entry;
    bool debug_console;             /* alias for console=ttyAM1 */
    char *console;                  /* ttynull / ttyAM1 / ttyAM0, NULL=unset */
    char *shell_socket;             /* UART2 server address HOST:PORT */
    char *provision;
    char *nand_file;
    char *preload;
    char *loader;
    char *fb;
    char *usb_socket;               /* A5KU server address HOST:PORT */
    char *nfc;                      /* NFC "virtual phone" chardev id */
    DeviceState *gpio;
    QEMUTimer *submicro_t;
    int submicro_step;
    bool submicro;
    bool submicro_wait_cpu;         /* HOT: strobes wait for the CPU */
    bool submicro_run;              /* strobes have started since power-on */
    uint8_t *submicro_frames;
    /* CA (Darwin) side of the release handshake (a5k_ca_*) */
    bool ca_s2req;                  /* p10.3, CPU output */
    int ca_phase;                   /* A5K_CA_IDLE / _HDR / _DATA */
    int ca_qn, ca_pos;
    struct { uint8_t cmd, dir; uint16_t len; uint8_t data[256]; } ca_q[8];
    QEMUTimer *ca_t, *ca_exp_t;
    int ca_exp_step;
    bool slot_b_due;                /* CPU sent slot A, waits for slot B */
    bool ca_readout;                /* exposure ended, read-out not sent */
    bool ca_req_pending;            /* S2REQ seen during a read-out */
    uint8_t ca_setting[22];         /* last CaptureSettingNotfy */
    uint16_t ca_raw_tv;             /* Tv for the current CA exposure */
    uint32_t ca_shutter_count;      /* exposures the micro ran this session */
    uint16_t raw_exposure_reference;
    DeviceState *still_aif;
    bool ca_exposure_data;          /* -M ca-exposure-data: Tv/Av echo */
    bool ca_exposure_hold;          /* -M ca-exposure-hold: shutter open Tv */
    int adc_key[4];                 /* qcode holding each ADC key ladder */
    bool key_shift;                 /* host Shift held (zoom speed) */
    bool key_shutter_s;             /* host S held */
    bool key_shutter_shift_s;       /* Shift was held when S was pressed */
    bool key_shutter_space;         /* host Space held */
    DeviceState *adc[2];
    uint8_t orientation_inputs;     /* high stimulus on ADC 0 ch6/ch7 */
    DeviceState *jog;               /* control-wheel counter */
    char *submicro_file;
    /* sub-micro RTC (docs/RE/emulator/RE_RTC.md section 7) */
    time_t rtc_offset;              /* seconds added to qemu_get_timedate */
    uint8_t rtc_set[6];             /* last applied TX clock write */
    bool rtc_set_valid;
    int rtc_ack;                    /* replies that still echo rtc_set */
    bool rtc_lost;
    bool wifi_off;                  /* wifi=off: mmc1 bus left empty */
    /* E-mount lens (docs/RE/emulator/RE_LENS_EMOUNT.md section 5) */
    char *lens;
    bool lens_ekit;
    bool lens_pwr_req;              /* slot-B TX TLV 0x0A data[1] bit0 */
    DeviceState *lens_dev;          /* a5k-lens (lens=ekit) */
    DeviceState *opd_dev;
    Chardev *lens_uart;             /* UART1's chardev: the lens' wire */
    /* sub-micro power-off (docs/RE/emulator/RE_REBOOT.md section A.5, 4.4) */
    uint8_t poff_req;               /* slot-B TX TLV 0x0A data[1] & 0x42 */
    bool poff_ack_logged;
    bool sm_rd_pending;             /* previous slot-A TX was a 0x41 */
    uint8_t sm_rd_hdr[5];           /* its bytes 1..5 (address, length) */
    uint8_t sm_mem[4][0x180];       /* micro memory regions (A.4 table) */
    uint8_t sa_tx_last[128];        /* last normal slot-A TX packet */
    uint8_t sa_tx_boot[128];        /* the first one after reset */
    bool sa_tx_valid, sa_tx_boot_valid;
    int poff_level;                 /* p0.10 latch as last reported */
    int poff_mode;                  /* A5K_POFF_* from poff= (auto) */
    char *poff;
    QEMUTimer *poff_t;
    /* boot shoot-mode (docs/RE/emulator/RE_MODE_DIAL.md): there is no mode-dial hardware
     * on the a5000 -- the "dial" is a soft dial persisted in Backup.  This
     * optional machine knob makes the stage-1 loader pre-set it in the RAM
     * Backup copy so the camera powers up in P/A/S/M/SCN instead of SCN. */
    char *shoot_mode;               /* -M shoot-mode=p|a|s|m|scn (name) */
    bool shoot_mode_set;            /* a valid name was parsed */
    uint8_t shoot_mode_enum;        /* Backup 0x1070009 exposure-mode value */
    uint8_t shoot_mode_dial;        /* Backup 0x10708BF mode-dial position */
    /* off kinds and the power lever (RE_REBOOT.md B.4, B.5, B.7) */
    uint8_t off_info[0x22];         /* slot-A TX +0x13..+0x21 (frame offs) */
    bool off_info_valid;            /* latched; cleared on power-on */
    bool powered_off;               /* VM suspended = camera off */
    DeviceState *wdt;               /* SoC watchdog (0xF2402000) */
    bool lever_on;                  /* power slide switch, kept on reset */
    Notifier wakeup;
    Notifier suspend;
    int reset_kind;                 /* A5K_RESET_* consumed on reset */
    /* warm off -> HOT resume (docs/RE/emulator/RE_WARM_RESUME.md section 3) */
    bool warm_resume;               /* -M warm-resume=on|off */
    char *wbi_snapshot;             /* -M wbi-snapshot=DIR (ram.bin+map.tsv):
                                     * SS factory-snapshot boot (device-private,
                                     * loaded at runtime; docs/RE/emulator/RE_WARM_RESUME) */
    bool ac_power;
    bool ccnr_gray;
    bool movie_scene;
    bool yc_codec;                  /* -M yc-codec: colour 1 B/px layers */
    bool movie_play;                /* -M movie-play: decode stock playback */
    bool v60;                       /* -M v60: real 59.94 Hz engine V */
    bool ac_power_override;         /* Keep replayed power fields by default. */
    bool hdmi;                      /* -M hdmi=on|off: cable plugged */
    char *hdmi_edid;                /* -M hdmi-edid=FILE */
    DeviceState *hdmi_tx, *cec;
    DeviceState *sysctl;            /* card-detect level, see a5k_set_sdcard */
    uint32_t sd_write_us;           /* card programming time per write */
    bool sd_card;                   /* -M / qom-set sd-card: slot switch */
    bool sd_card_boot_off;          /* -M sd-card=off: card out at power-on */
    bool sd_write_protect;          /* physical tab position */
    bool dram_retained;             /* last off kept DDR in self-refresh */
    uint32_t hot_entry;             /* resume vector for the HOT reset */
    uint8_t *handoff_pristine;      /* factory hand-off ROM blob copy */
    bool handoff_live;              /* blob holds a live page copy */
    bool ss_after_stage1;           /* SS chosen: snapshot after stage 1 */
    bool flash_up;                  /* flash head popped up (key F) */
    bool flash_prefire;             /* -M flash-prefire: capture-time flash */
    bool flash_charge;              /* charge request, slot-B TLV 0x0A */
    uint32_t flash_recharge;        /* -M flash-recharge: ms after a fire */
    uint32_t flash_drained;         /* ms of charging still needed */
    int64_t flash_charge_at;        /* virtual ms of the last charge update */
    uint8_t flash_tx_last[3][5];    /* trace: last slot-B TLV 0x03/08/0A */
    uint8_t flash_st_last;          /* trace: last FULL/BUSY byte + 0x80 */
    bool flash_light;               /* -M flash-light: main flash in RAW */
    int flash_main;                 /* main output code of this capture, -1 */
    bool panel_flipped;
    bool key_panel;
    GICState *gic;                  /* MPCore distributor (a5k_gic_keep) */
    bool gic_kept;                  /* config below valid for the next HOT */
    bool gic_edge[GIC_MAXIRQ];
    uint8_t gic_target[GIC_MAXIRQ];
    uint8_t gic_prio1[GIC_INTERNAL][GIC_NCPU];
    uint8_t gic_prio2[GIC_MAXIRQ - GIC_INTERNAL];
    char *cmdline;
    uint8_t *kernel, *initrd;
    size_t kernel_len, initrd_len;
    Notifier init_done;
    MemoryRegion prov_rom;
    MemoryRegion iram;
    MemoryRegion arm7_sram;
};

/* ---- boot: ATAGs + a 4-instruction stub, like the Sony bootloader ---- */

#define ATAG_NONE    0x00000000
#define ATAG_CORE    0x54410001
#define ATAG_MEM     0x54410002
#define ATAG_INITRD2 0x54420005
#define ATAG_CMDLINE 0x54410009

static void a5k_write_atags(const char *cmdline, uint32_t initrd_size)
{
    uint32_t buf[1024];
    int n = 0;

    buf[n++] = 5; buf[n++] = ATAG_CORE;
    buf[n++] = 1; buf[n++] = 4096; buf[n++] = 0;

    buf[n++] = 4; buf[n++] = ATAG_MEM;
    buf[n++] = 200 * MiB; buf[n++] = 0x80000000;
    buf[n++] = 4; buf[n++] = ATAG_MEM;
    buf[n++] = 312 * MiB; buf[n++] = 0x8C800000;

    if (initrd_size) {
        buf[n++] = 4; buf[n++] = ATAG_INITRD2;
        buf[n++] = A5K_INITRD_ADDR; buf[n++] = initrd_size;
    }

    size_t len = strlen(cmdline) + 1;
    if (len > 3000) {
        error_report("sony-a5000: command line too long");
        exit(1);
    }
    uint32_t words = (len + 3) / 4;
    buf[n++] = 2 + words; buf[n++] = ATAG_CMDLINE;
    memset(&buf[n], 0, words * 4);
    memcpy(&buf[n], cmdline, len);
    n += words;

    buf[n++] = 0; buf[n++] = ATAG_NONE;

    for (int i = 0; i < n; i++) {
        buf[i] = cpu_to_le32(buf[i]);
    }
    rom_add_blob_fixed("a5k.atags", buf, n * 4, A5K_ATAG_ADDR);
}

/*
 * The Sony head.S never validates r2/ATAGs (its early init clobbers r2).
 * The bootloader instead hands over the command line through a magic
 * block at PA 0x80033000: "kemco" followed by the cmdline (setup_arch:
 * strncmp(p, "kemco", 5), then copies from p+5, '\n'/'\r' -> ' ').
 * Memory layout then comes from the mem=/memrsv= parameters.
 */
#define A5K_KEMCO_ADDR      0x80033000ULL
static void a5k_write_kemco(const char *cmdline)
{
    size_t len = strlen(cmdline);
    if (len + 6 > 0x1000) {
        error_report("sony-a5000: command line too long for kemco block");
        exit(1);
    }
    char *buf = g_malloc0(len + 6);
    memcpy(buf, "kemco", 5);
    memcpy(buf + 5, cmdline, len);
    address_space_write(&address_space_memory, A5K_KEMCO_ADDR,
                        MEMTXATTRS_UNSPECIFIED, buf, len + 6);
    g_free(buf);
}

/*
 * GICD_ITARGETSR8..63 (SPIs 32..255) as the Sony bootloader leaves them:
 * read from the real camera (re/device/hwdump/GICD.BIN, offset 0x820, fw
 * 1.10, running system).  Sony's gic_dist_init never programs targets and
 * irq_select_affinity (0x4004f0d8) derives each IRQ's affinity from this
 * byte, so it decides which CPU gets which interrupt -- e.g. the per-CPU
 * tick timers 153/155/156/157 -> CPU0/1/2/3 (without that, CPUs 1-3 get no
 * tick, RCU callbacks never run there and rcu_barrier() hangs umount).
 * Bytes that are 0 (IRQ unused on the real camera) become CPU0 here so a
 * source that is enabled anyway is not lost [deviation, harmless].
 */
static const uint32_t a5k_gicd_itargetsr[56] = {
    0x04010102, 0x04040404, 0x02020202, 0x02020202,
    0x02020202, 0x02020202, 0x02020202, 0x02020202,
    0x04020202, 0x04040404, 0x04040404, 0x02020201,
    0x04020200, 0x01040404, 0x02020000, 0x00000400,
    0x02020000, 0x02020200, 0x02020202, 0x04000000,
    0x00000400, 0x00000000, 0x02040100, 0x01040101,
    0x01010101, 0x04040104, 0x01040004, 0x01040101,
    0x01010004, 0x04020101, 0x02010101, 0x02010804,
    0x04010804, 0x04040404, 0x01010104, 0x02040402,
    0x02040402, 0x02020204, 0x02020202, 0x01010102,
    0x00010101, 0x01010101, 0x01020100, 0x01010101,
    0x02020201, 0x01020202, 0x01010002, 0x00010100,
    0x01000101, 0x01010101, 0x01000101, 0x01010101,
    0x01010101, 0x01010101, 0x00000000, 0x01010000,
};

static void a5k_write_stub(void)
{
    /*
     * What the Sony bootloader does before entering the kernel:
     *  - program the SPI targets (a5k_gicd_itargetsr, real-camera values);
     *  - make the ack-less frame sources edge-triggered: SYSV 98/99 and the
     *    VPH vsyncs 101/102 (their av-cam handlers never touch the device,
     *    as level interrupts they would re-enter endlessly) [hypothesis];
     *  - same for the NFC data-ready IRQ 125 (P0.4, ICFGR7 bit 27): its
     *    ISR nfc_rsrc_irq only posts an event, one reader command must be
     *    one ISR run (docs/RE/emulator/RE_NFC.md section 4.3) [hypothesis];
     *  - and for the lens chip-select IRQ 126 (P0.5 = LENS_CS, ICFGR7 bit
     *    29): av-cam's handler 43a4a730 takes the RX ring once per edge and
     *    never touches the GPIO block; LENS_CS stays high for a whole lens
     *    frame, so as a level input it re-entered and handed the body
     *    partial frames (header NG on every sync reply)
     *    (docs/RE/emulator/RE_ENGINE_START.md) [hypothesis];
     *  - and for the sub-micro strobe p0.12 (IRQ 133, ICFGR8 bit 11) and
     *    the CA "ExpBefore" line p0.16 (IRQ 144, ICFGR9 bit 1): the link
     *    state machine counts one event 0 per p0.12 edge, 4369a978 one
     *    callback per p0.16 edge; as level inputs held for the GPIO pulse
     *    they re-entered ~30x per edge and raced the command exchange's
     *    data phase (RE_ENGINE_START.md section 2.4) [hypothesis];
     *  - and for the shutter lines p0.1/p0.11/p0.13/p1.5 (IRQ 122, 132,
     *    134, 142: ICFGR7 bit 21, ICFGR8 bits 9, 13, 29): the handlers mask
     *    the pair and open the opposite line afterwards, so an edge that
     *    arrives while a CPU is busy has to stay pending.  As level inputs
     *    the 1 ms GPIO pulse could pass unseen and the press was lost
     *    (docs/RE/emulator/RE_ENGINE_TICK.md section 12.6) [hypothesis];
     *  - r0 = 0, r1 = machine id, r2 = tags, jump to the kernel.
     */
    uint32_t stub[A5K_STUB_TABLE + 58] = {
        0xe59f3048,             /* ldr r3, =0xF8001820        */
        0xe59f4048,             /* ldr r4, =0xF8001900        */
        0xe28f605c,             /* add r6, pc, #0x5c (table)  */
        0xe4965004,             /* 1: ldr r5, [r6], #4        */
        0xe4835004,             /* str r5, [r3], #4           */
        0xe1530004,             /* cmp r3, r4                 */
        0x3afffffb,             /* blo 1b                     */
        0xe59f3034,             /* ldr r3, =0xF8001C18 (ICFGR6) */
        0xe59f5034,             /* ldr r5, =0x28A0            */
        0xe5835000,             /* str r5, [r3]               */
        0xe59f511c,             /* ldr r5, =0x28200000        */
        0xe5835004,             /* str r5, [r3, #4] (ICFGR7)  */
        0xe59f5118,             /* ldr r5, =0x20002A00        */
        0xe5835008,             /* str r5, [r3, #8] (ICFGR8)  */
        0xe3a05002,             /* mov r5, #2                 */
        0xe583500c,             /* str r5, [r3, #12] (ICFGR9) */
        0xe3a00000,             /* mov r0, #0                 */
        0xe59f1014,             /* ldr r1, =A5K_MACH_ID       */
        0xe59f2014,             /* ldr r2, =A5K_ATAG_ADDR     */
        0xe59ff014,             /* ldr pc, =A5K_KERNEL_ADDR   */
        0xf8001820,
        0xf8001900,
        0xf8001c18,
        0x000028a0,             /* IRQ 98, 99, 101, 102 edge-triggered */
        A5K_MACH_ID,
        (uint32_t)A5K_ATAG_ADDR,
        (uint32_t)A5K_KERNEL_ADDR,
    };
    for (int i = 0; i < 56; i++) {
        uint32_t w = a5k_gicd_itargetsr[i];
        for (int b = 0; b < 4; b++) {
            if (!((w >> (8 * b)) & 0xff)) {
                w |= 1u << (8 * b);
            }
        }
        stub[A5K_STUB_TABLE + i] = w;
    }
    stub[A5K_STUB_TABLE + 56] = 0x28200000;     /* ICFGR7 */
    stub[A5K_STUB_TABLE + 57] = 0x20002a00;     /* ICFGR8 */
    for (size_t i = 0; i < ARRAY_SIZE(stub); i++) {
        stub[i] = cpu_to_le32(stub[i]);
    }
    /* the kernel entry literal (word A5K_STUB_ENTRY) is left out of the ROM
     * blobs: a5k_boot_reset() writes it on every reset (normally
     * A5K_KERNEL_ADDR; the updater core enters elsewhere) */
    rom_add_blob_fixed("a5k.stub", stub, A5K_STUB_ENTRY * 4, A5K_STUB_ADDR);
    rom_add_blob_fixed("a5k.stub-gicd", &stub[A5K_STUB_TABLE], 58 * 4,
                       A5K_STUB_ADDR + A5K_STUB_TABLE * 4);
}

/*
 * Secondary-core boot ROM behaviour: wait for an event, then jump to the
 * address the boot CPU stored at 0xC0005010 + 4*(cpu-1)
 * (cxd90014_smp_init writes cxd90014_secondary_entry there and issues SEV).
 */
#define A5K_SMP_STUB_ADDR   0x80025200ULL
static void a5k_write_smp_stub(void)
{
    uint32_t stub[] = {
        0xee103fb0,             /* mrc p15, 0, r3, c0, c0, 5  (MPIDR) */
        0xe2033003,             /* and r3, r3, #3                     */
        0xe2433001,             /* sub r3, r3, #1                     */
        0xe59f2014,             /* ldr r2, =0xC0005010                */
        0xe0822103,             /* add r2, r2, r3, lsl #2             */
        0xe320f002,             /* 1: wfe                             */
        0xe5920000,             /* ldr r0, [r2]                       */
        0xe3500000,             /* cmp r0, #0                         */
        0x0afffffb,             /* beq 1b                             */
        0xe12fff10,             /* bx r0                              */
        0xc0005010,
    };
    for (size_t i = 0; i < ARRAY_SIZE(stub); i++) {
        stub[i] = cpu_to_le32(stub[i]);
    }
    rom_add_blob_fixed("a5k.smpstub", stub, sizeof(stub), A5K_SMP_STUB_ADDR);
}

static void a5k_cpu_reset(void *opaque)
{
    ARMCPU *cpu = opaque;
    CPUState *cs = CPU(cpu);

    cpu_reset(cs);
    if (cs->cpu_index == 0) {
        cpu_set_pc(cs, A5K_STUB_ADDR);
    } else {
        cpu_set_pc(cs, A5K_SMP_STUB_ADDR);
    }
}

static void a5k_regfile_ex(const char *name, hwaddr base, uint64_t size,
                           const char *init, const char *autoclear, int prio)
{
    DeviceState *d = qdev_new("cxd90014-regfile");
    qdev_prop_set_string(d, "name", name);
    qdev_prop_set_uint64(d, "size", size);
    qdev_prop_set_uint64(d, "base", base);
    if (init) {
        qdev_prop_set_string(d, "init", init);
    }
    if (autoclear) {
        qdev_prop_set_string(d, "autoclear", autoclear);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(d), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(d), 0, base, prio);
}

static void a5k_regfile(const char *name, hwaddr base, uint64_t size)
{
    a5k_regfile_ex(name, base, size, NULL, NULL, -1000);
}

/*
 * Sub-micro (power/front micro) HLE, transport level only
 * (docs/RE/emulator/RE_SUBMICRO_LINK.md).  The micro strobes p0.12 (IRQ 133, link event
 * 0) while its request line p3.17 stays low; av-cam then runs one 128-byte
 * full-duplex exchange: CPU status frame (type 0x31) out, micro status frame
 * (0x30) in.  On its periodic tick the CPU also clocks a 128-byte slot-A
 * packet; the micro's slot-A (0x20) comes back.  Both reply frames are the
 * real camera's own frames from the WBI snapshot (data/submicro_frames.bin;
 * the power-off flag in TLV 3 cleared, CRC-16/CCITT-FALSE recomputed).
 * Contents are replayed as-is, never synthesised.
 */
/* CRC-16/CCITT-FALSE over bytes 0..125, stored little-endian at 126 */
static void a5k_submicro_crc(uint8_t *f)
{
    uint16_t c = 0xffff;
    for (int i = 0; i < 126; i++) {
        c ^= f[i] << 8;
        for (int b = 0; b < 8; b++) {
            c = (c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1;
        }
    }
    f[126] = c;
    f[127] = c >> 8;
}

/*
 * The media-slot switches are read by the sub-micro and reported in slot A:
 * byte 2 bit4 = slot 0 (SD/MS combo) card present, bit0 = slot 0 second
 * flag [? lock], bit5/bit1 = slot 1 (av-cam 439161D4/439162A8, used when the
 * slot config mode is <= 1; task 48 turns them into the 0x28017C front-media
 * notify that mcmn_drv forwards to libInfraMediaDetect).  The snapshot frame
 * says "no card"; with an SD drive attached, model the closed switch.
 */
static void a5k_submicro_card_inserted(uint8_t *frames)
{
    frames[2] |= 0x10;
    a5k_submicro_crc(frames);
}

/*
 * Front keys are read by the sub-micro too: slot A bytes 28/29 are the
 * "CAkey1" word (av-cam field parser 43AC73AE: b28 | b29 << 8, copied to the
 * task-48 state +24 = 0x43ED43C8 and served to input.ko on sync queue
 * 0x280132).  input.ko's key table (Backup 0x1120000): bit1 = PLAY (0x1F7),
 * bit2 = MENU (0x1AB), both active high; bit0 = the power lever, a held
 * two-position slide switch (BF_KEY_POWER_SLIDE), 1 = ON, input.ko keycode
 * 0x0002 POWER "pressed" while it is 0 (RE_REBOOT.md B.5).  The snapshot
 * word is 0x0201.
 */
#define A5K_LEVER_BIT       0
/*
 * bit 9 (byte 29 bit 1) = FLASH_POPUP, active low: 1 = flash down
 * (input.ko key 0x7094, docs/RE/emulator/RE_ENGINE_TICK.md "CAkey1"; the
 * snapshot word 0x0201 has it set).  V: bit position from input.ko's key
 * table; H: the switch closes when the head is down.
 */
#define A5K_FLASH_DOWN_BIT  9
static void a5k_submicro_front_key(A5KMachineState *s, int bit, bool down)
{
    if (!s->submicro_frames) {
        return;
    }
    uint8_t *b = &s->submicro_frames[28 + bit / 8];
    if (down) {
        *b |= 1 << (bit % 8);
    } else {
        *b &= ~(1 << (bit % 8));
    }
    a5k_submicro_crc(s->submicro_frames);
}

/*
 * Battery-backed clock of the sub-micro (docs/RE/emulator/RE_RTC.md sections 1.1, 7).
 * RX slot A bytes 6..12 = {status 2 = valid, yy, mon, day, hour, min, sec},
 * binary, UTC, year 2000 + yy (av-cam 43AC65FA).  Time source: the QEMU RTC
 * (-rtc base=...) plus a session offset set by the CPU's clock writes.
 */
static void a5k_rtc_now(A5KMachineState *s, uint8_t *b)
{
    struct tm tm;

    qemu_get_timedate(&tm, s->rtc_offset);
    /*
     * udate_get_localtime clamps to [Backup default year (2014), 2037] and
     * rewrites the RTC when outside (RE_RTC.md section 2 step 5): keep the
     * reported year inside that range.
     */
    int year = MIN(MAX(tm.tm_year + 1900, 2014), 2037);
    b[0] = year - 2000;
    b[1] = tm.tm_mon + 1;
    b[2] = tm.tm_mday;
    b[3] = tm.tm_hour;
    b[4] = tm.tm_min;
    b[5] = tm.tm_sec;
}

/*
 * CPU -> micro "set clock": TX slot A (type 0x21) bytes 4..10 =
 * {0x02, yy, mon, day, hour, min, sec} UTC (av-cam 43AC663E).  The TX
 * builder 43914E28 keeps the request pending until rx[6] has bit 1 set and
 * rx[7..12] echo the written yy..ss, so the written bytes are reported
 * verbatim until the request is dropped, then the clock ticks on from them.
 * Observed: after the ack the CPU sends TX byte 4 = 0 again, so one request
 * is applied once (on its first packet) and the next write re-arms.
 */
#define A5K_RTC_ACK_REPLIES 20      /* hypothesis: cap of ~1 s of ticks */

static void a5k_rtc_tx(A5KMachineState *s, const uint8_t *tx)
{
    const uint8_t *w = tx + 5;
    struct tm want = { 0 }, now;

    if (tx[0] != 0x21) {
        return;
    }
    if (tx[4] != 2) {
        s->rtc_ack = 0;             /* request acknowledged and dropped */
        s->rtc_set_valid = false;
        return;
    }
    if (s->rtc_set_valid && !memcmp(s->rtc_set, w, 6)) {
        return;
    }
    if (w[1] < 1 || w[1] > 12 || w[2] < 1 || w[2] > 31 || w[3] > 23 ||
        w[4] > 59 || w[5] > 59) {
        qemu_log_mask(LOG_GUEST_ERROR, "sony-a5000: bad RTC write "
                      "%02x %02x %02x %02x %02x %02x\n",
                      w[0], w[1], w[2], w[3], w[4], w[5]);
        return;
    }
    want.tm_year = 100 + w[0];
    want.tm_mon = w[1] - 1;
    want.tm_mday = w[2];
    want.tm_hour = w[3];
    want.tm_min = w[4];
    want.tm_sec = w[5];
    qemu_get_timedate(&now, 0);
    s->rtc_offset = mktimegm(&want) - mktimegm(&now);
    memcpy(s->rtc_set, w, 6);
    s->rtc_set_valid = true;
    s->rtc_ack = A5K_RTC_ACK_REPLIES;
    info_report("sony-a5000: sub-micro RTC set to 20%02u-%02u-%02u "
                "%02u:%02u:%02u UTC", w[0], w[1], w[2], w[3], w[4], w[5]);
}

/*
 * Micro memory read/written through slot-A packets 0x41 (docs/RE/emulator/RE_REBOOT.md
 * section A.4): the four regions of av-cam's table 0x43EA797C.  On a cold
 * power-off av-cam reads 0x20000500 and 0x00030100 (256 bytes each) and
 * only commits the micro's power mode 0x0D20 once both reads completed.
 * hypothesis: the real content is unknown; nothing on the off path checks
 * it, so zero-filled regions stand in.
 */
static const struct {
    uint32_t addr, len;
} a5k_sm_regions[4] = {
    { 0x00010100, 0x080 },
    { 0x00020280, 0x180 },
    { 0x20000500, 0x100 },
    { 0x00030100, 0x100 },
};

static uint8_t *a5k_sm_mem(A5KMachineState *s, uint32_t addr, int n)
{
    for (int i = 0; i < ARRAY_SIZE(a5k_sm_regions); i++) {
        uint32_t off = addr - a5k_sm_regions[i].addr;
        if (addr >= a5k_sm_regions[i].addr &&
            off + n <= a5k_sm_regions[i].len) {
            return s->sm_mem[i] + off;
        }
    }
    qemu_log_mask(LOG_UNIMP, "sony-a5000: sub-micro memory 0x%08x+%d "
                  "outside the known regions (zeros)\n", addr, n);
    return NULL;
}

/*
 * Slot-A 0x41 = CPU memory request (av-cam 43915604/4391383C): bytes 1..4
 * micro address (LE), byte 5 = length (<= 0x78), bit 7 = write with the data
 * at 6...  The answer is due in the RX of the NEXT exchange (the micro loads
 * its TX before the transfer): type 0x40, bytes 1..4 address echo [? not
 * checked by av-cam], byte 5 length, data at 6.. (parser 439149F8/43913AC0).
 * A write is answered with length 0 [? write ack not decoded; not used on
 * the power-off path].
 */
static void a5k_submicro_mem_reply(A5KMachineState *s, uint8_t *out)
{
    uint32_t addr = ldl_le_p(s->sm_rd_hdr);
    bool wr = s->sm_rd_hdr[4] & 0x80;
    int n = wr ? 0 : MIN(s->sm_rd_hdr[4] & 0x7f, 0x78);
    uint8_t *m = n ? a5k_sm_mem(s, addr, n) : NULL;

    memset(out, 0, 128);
    out[0] = 0x40;
    memcpy(out + 1, s->sm_rd_hdr, 4);
    out[5] = n;
    if (m) {
        memcpy(out + 6, m, n);
    }
    a5k_submicro_crc(out);
}

static void a5k_submicro_mem_tx(A5KMachineState *s, const uint8_t *tx)
{
    s->sm_rd_pending = tx[0] == 0x41;
    if (!s->sm_rd_pending) {
        return;
    }
    memcpy(s->sm_rd_hdr, tx + 1, 5);
    if (tx[5] & 0x80) {
        int n = MIN(tx[5] & 0x7f, 0x78);
        uint8_t *m = a5k_sm_mem(s, ldl_le_p(tx + 1), n);
        if (m) {
            memcpy(m, tx + 6, n);
        }
    }
}

/*
 * Off data in the slot-A TX frame (docs/RE/emulator/RE_REBOOT.md B.1, B.4).  upm
 * k_upm_snd_hcrn_ura sends the end data (factor, warm, restart) to av-cam;
 * av-cam's TX item 38 writer 439126DC fills +0x1B (0x80 | warm), +0x1C..+0x1D
 * (439121A8: restart kind delay, returns next boot 32 / 33), +0x1E = factor,
 * +0x1F..+0x21 = wake masks (Backup 0x28000D for factor 7, 0x28000A for the
 * factors listed in 0x28000F, else 00 01 81); item 42 writer 43915AC0 sets
 * +0x13 bit 0 = off data valid, +0x14 = factor, +0x15 = next boot code
 * (0x20 = power up again, 0x21 = stay off).  The micro acts on the last
 * valid set at the p0.10 drop, so it is latched until power-on.
 */
#define A5K_OFF_VALID       0x13    /* bit 0 */
#define A5K_OFF_FACTOR      0x14
#define A5K_OFF_NEXT        0x15    /* 0x20 restart, 0x21 (0x1F) stay off */
#define A5K_OFF_WARM        0x1B    /* bit 0: 1 warm (type 27), 0 cold */
#define A5K_OFF_WAKE        0x1F    /* +0x1F..+0x21 wake masks */
#define A5K_OFF_NEXT_RESTART 0x20

static void a5k_submicro_off_latch(A5KMachineState *s, const uint8_t *tx)
{
    const uint8_t *o = s->off_info;

    if (tx[0] != 0x21 || !(tx[A5K_OFF_VALID] & 1)) {
        return;
    }
    if (s->off_info_valid &&
        !memcmp(s->off_info + A5K_OFF_VALID, tx + A5K_OFF_VALID,
                sizeof(s->off_info) - A5K_OFF_VALID)) {
        return;
    }
    memcpy(s->off_info + A5K_OFF_VALID, tx + A5K_OFF_VALID,
           sizeof(s->off_info) - A5K_OFF_VALID);
    s->off_info_valid = true;
    info_report("sony-a5000: sub-micro off data: factor %d, next 0x%02x "
                "(%s), %s, wake %02x %02x %02x", o[A5K_OFF_FACTOR],
                o[A5K_OFF_NEXT],
                o[A5K_OFF_NEXT] == A5K_OFF_NEXT_RESTART ? "restart" : "off",
                (o[A5K_OFF_WARM] & 1) ? "warm" : "cold", o[A5K_OFF_WAKE],
                o[A5K_OFF_WAKE + 1], o[A5K_OFF_WAKE + 2]);
}

static void a5k_submicro_slot_a(A5KMachineState *s, const uint8_t *tx,
                                uint8_t *out)
{
    if (s->sm_rd_pending) {
        a5k_submicro_mem_reply(s, out);
    } else {
        memcpy(out, s->submicro_frames, 128);
        if (s->ac_power_override) {
            /* ACV status valid; 439113A8 decodes 0x20 as AC power. */
            out[0x28] |= 1;
            out[0x38] = (out[0x38] & ~0x30) | (s->ac_power ? 0x20 : 0x10);
        }
        out[6] = 2;                 /* clock valid (bit 1 = write ack) */
        if (s->rtc_ack > 0) {
            s->rtc_ack--;
            memcpy(out + 7, s->rtc_set, 6);
        } else {
            a5k_rtc_now(s, out + 7);
        }
        a5k_submicro_crc(out);
    }
    a5k_submicro_mem_tx(s, tx);
    a5k_submicro_off_latch(s, tx);
    if (tx[0] != 0x41) {
        memcpy(s->sa_tx_last, tx, 128);
        s->sa_tx_valid = true;
        if (!s->sa_tx_boot_valid) {
            memcpy(s->sa_tx_boot, tx, 128);
            s->sa_tx_boot_valid = true;
        }
    }
}

/* find TLV @id in a slot-B frame (RE_SUBMICRO_LINK.md section 3.1) */
static uint8_t *a5k_submicro_tlv(uint8_t *f, int id, int minlen)
{
    int end = MIN(4 + f[2], 126);

    for (int o = 4; o + 4 <= end; o += 4 + f[o + 1]) {
        if (f[o] == id) {
            return f[o + 1] >= minlen && o + 4 + minlen <= end ?
                   f + o + 4 : NULL;
        }
    }
    return NULL;
}

/*
 * Flash charge (docs/RE/flash/0003 section 6.1), only with -M
 * flash-prefire=on.  It advances while the CPU requests charge.  The micro
 * reports BUSY for the first four fifths and FULL at the end.  The duration
 * is a test input; the real one is not known.
 */
static bool a5k_flash_busy(A5KMachineState *s)
{
    return s->flash_drained > s->flash_recharge / 5;
}

static void a5k_flash_update(A5KMachineState *s)
{
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);

    if (s->flash_charge) {
        s->flash_drained -= MIN(now - s->flash_charge_at, s->flash_drained);
    }
    s->flash_charge_at = now;
}

/*
 * Trace only (no behaviour): the flash request TLVs of the CPU's slot-B
 * frame, logged when they change, with the virtual time in ms.  TLV 0x03
 * data[2] = strobe mode, TLV 0x08 data[1] bits 4-6 = red-eye flash counter
 * and bit 7 = fire request, TLV 0x0A data[0] bit 2 = charge request
 * (docs/RE/flash/0003 section 3.1, D).  Up to five data bytes are logged.
 */
static void a5k_flash_trace_tx(A5KMachineState *s, uint8_t *tx)
{
    static const uint8_t ids[3] = { 0x03, 0x08, 0x0a };

    for (int i = 0; i < 3; i++) {
        uint8_t *t = a5k_submicro_tlv(tx, ids[i], 1);
        uint8_t cur[5] = { 0 };
        char hex[16];
        int n;

        if (!t) {
            continue;
        }
        n = MIN(t[-3], 5);
        memcpy(cur, t, n);
        if (!memcmp(cur, s->flash_tx_last[i], sizeof(cur))) {
            continue;
        }
        memcpy(s->flash_tx_last[i], cur, sizeof(cur));
        for (int k = 0; k < 5; k++) {
            snprintf(hex + 3 * k, 4, "%02x ", cur[k]);
        }
        hex[14] = 0;
        trace_a5k_flash_tx(ids[i], t[-3], hex,
                           qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
    }
}

/*
 * Lens power is switched by the micro (Backup 0x01250007 = 1): the CPU asks
 * in its slot-B TLV 0x0A data[1] bit0 (av-cam 436B760C), the micro answers
 * in TLV 0x03 data[3] bit0 (consumer 436B75CC; RE_LENS_EMOUNT.md 2.3).  Only
 * acknowledged with a lens model attached (lens=ekit).
 *
 * Power mode of the link (docs/RE/emulator/RE_REBOOT.md sections A.2, A.3): the CPU asks
 * for mode 0x0D20 (cold power-off) with TX TLV 0x0A data[1] bit 6 and for
 * 0x0D09 with bit 1 (av-cam 4369C580); the slot-B RX parser 4369B88C only
 * commits the mode once the micro reports RX TLV 0x03 data[1] bit 6 (resp.
 * bit 0 for 0x0D09 [? static only, not exercised]).  The snapshot frame
 * comes from a camera that was powering off (bit 6 set; mkdata.py clears
 * it), so the ack follows the request: set while requested.  Answered in
 * the same exchange [? real micro latency unknown; 4369B88C re-checks every
 * frame].
 */
static void a5k_submicro_slot_b(A5KMachineState *s, uint8_t *tx, uint8_t *out)
{
    uint8_t *t;
    bool dirty = false;

    if (tx[0] == 0x31) {
        a5k_flash_trace_tx(s, tx);
    }
    if (tx[0] == 0x31 && (t = a5k_submicro_tlv(tx, 0x0a, 2))) {
        a5k_flash_update(s);
        s->flash_charge = t[0] & 4;
        s->lens_pwr_req = t[1] & 1;
        if (s->lens_dev) {
            /* the micro switches the lens supply with its ack */
            qemu_set_irq(qdev_get_gpio_in(s->lens_dev, 2), s->lens_pwr_req);
        }
        s->poff_req = t[1] & 0x42;
    }
    memcpy(out, s->submicro_frames + 128, 128);
    if (s->flash_up && (t = a5k_submicro_tlv(out, 0x0b, 1)) &&
        (t[0] & 7) == 2) {
        /* Slot B provides the popup feedback separately from the Slot A key. */
        t[0] = (t[0] & ~7) | 1;
        dirty = true;
    }
    if (s->flash_prefire && (t = a5k_submicro_tlv(out, 0x0b, 13))) {
        /* bit 0 = FULL, bits 1-2 = BUSY */
        t[12] = (t[12] & ~7) | !s->flash_drained | a5k_flash_busy(s) << 1;
        dirty = true;
        if (s->flash_st_last != (0x80 | (t[12] & 7))) {
            s->flash_st_last = 0x80 | (t[12] & 7);
            trace_a5k_flash_status(t[12] & 1, (t[12] >> 1) & 3,
                                   s->flash_drained,
                                   qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
        }
    }
    if (s->lens_ekit && s->lens_pwr_req &&
        (t = a5k_submicro_tlv(out, 0x03, 4))) {
        t[3] |= 1;
        dirty = true;
    }
    if (s->poff_req && (t = a5k_submicro_tlv(out, 0x03, 2))) {
        if (s->poff_req & 0x40) {
            t[1] |= 0x40;
        }
        if (s->poff_req & 0x02) {
            t[1] |= 0x01;
        }
        dirty = true;
        if (!s->poff_ack_logged) {
            s->poff_ack_logged = true;
            info_report("sony-a5000: sub-micro power-off request "
                        "acknowledged (TLV 0x0a data[1] = 0x%02x)",
                        s->poff_req);
        }
    }
    if (dirty) {
        a5k_submicro_crc(out);
    }
}

/*
 * CA (camera adapter = the sub-micro's "Darwin" firmware) side of the CAIF
 * release handshake (docs/RE/emulator/RE_ENGINE_START.md section 2).
 *
 * Transport (RE_SUBMICRO_LINK.md 1.3): p3.17 high + a p0.12 edge -> 8-byte
 * header {x, cat, cmd, dir, len16, 0, 0} on SIO ch3; with len != 0 a second
 * p0.12 edge starts the data phase.  dir = 2 is the micro polling for a
 * command the CPU has queued (the CPU then sends the queued payload TX-only,
 * whatever length the poll announces); otherwise micro -> CPU data follows.
 *
 * Category-3 commands [V, av-cam row table 0x43EA7534, allocators, SndEvent
 * 0x43753224 and RcvEvent 0x43753340, which accepts only the cmd it waits
 * for]:  micro -> CPU  0 CaptureStartRes (>=15 B, data[0] = 0 = accepted,
 * bit 0 = retry), 2 FocalLengthNotify (>=0x53), 3 ExposureEndNotify (>=10),
 * 5 CaptureDataComm, 6 PrefireStartNotify (>=0x18), 9 PrefireEnableNotify,
 * 10 PupilPositionNotify (>=10), 12 EBCCalcNotify;  CPU -> micro  1
 * CaptureSettingNotfy (22 B), 4 ExposureEndRes (2), 7 PrefireStartRes (4),
 * 8 MainfireValueNotify (10), 11 DefocusValueNotify (0xD2, never sent on
 * the a5000: its predicate 0x43A58EE2 returns 0).
 * Lines [V]: S2REQ = p10.3 (CPU), ExposureReady = p7.15 (CPU, SndEvent 2/7),
 * ImageRead = p7.13 (CPU, SndEvent 5/6), p0.16 = micro "ExpBefore" (high:
 * 0x4369A978 runs the slot-0 callback, which the capture job sets to
 * 0x43A8D776 = event flag 0x13 bit 0x40) / "ExpStartComp" (low, slot 1).
 *
 * Sequence of a non-flash still (capture job 0x43A89824 stages 0..7):
 * S2REQ high -> cmd 0 -> poll for cmd 1 -> cmd 2, cmd 10 -> (CPU raises
 * p7.15) -> p0.16 high, p0.16 low -> exposure -> cmd 3 -> S2REQ low ->
 * (CPU raises p7.13 = ImageReadStart) -> cmd 5 (0x608 B), cmd 12.
 * Order [V]; delays and payload contents (zero) are the HLE's [H].
 */
enum { A5K_CA_IDLE, A5K_CA_HDR, A5K_CA_DATA };

static void a5k_ca_strobe(A5KMachineState *s)
{
    s->submicro_step ^= 1;
    trace_a5k_ca_strobe(s->submicro_step, s->ca_phase);
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 12), s->submicro_step);
}

/* queue a micro -> CPU command (dir 0) or a poll for a CPU command (dir 2) */
/*
 * Room for a micro -> CPU payload.  The link's receive allocator of each
 * row (fn1, e.g. 4369A1E0 for cmd 0) asks the variable pool 0x43D684A0
 * (4355DAA0) for max(len, minimum) bytes, but the driver writes the 8-byte
 * CAIF header plus len bytes into the block [V]:
 *   - a request of up to 20 bytes gets a 32-byte uipc block (osal_uipc
 *     3F04BD6C/3F04DE58), 12-byte uipc header, so 12 bytes of room;
 *   - a larger one gets exactly (size + 0x2B) & ~0x1F bytes from the
 *     first-fit area (3F04BD48, 3F04E0C8), so that minus 0x14.
 * A longer answer overruns the block.  With CaptureStartRes at its minimum
 * (15 bytes) the SIO copy (43918FB8..FC2) cleared the low 3 bytes of the
 * next free block's link, and the kernel faulted later in the pool or in a
 * mailbox (about 1 capture in 3).  The real micro must keep within this
 * room [V by the constraint]; the lengths themselves are H.
 */
static int a5k_ca_room(int min)
{
    return min <= 20 ? 12 : ((min + 0x2b) & ~0x1f) - 0x14;
}

static void a5k_ca_post(A5KMachineState *s, uint8_t cmd, uint8_t dir,
                        uint16_t len, int64_t delay_ns)
{
    if (s->ca_qn >= ARRAY_SIZE(s->ca_q)) {
        return;
    }
    s->ca_q[s->ca_qn].cmd = cmd;
    s->ca_q[s->ca_qn].dir = dir;
    s->ca_q[s->ca_qn].len = len;    /* payload: zeros [H] */
    memset(s->ca_q[s->ca_qn].data, 0, sizeof(s->ca_q[0].data));
    s->ca_qn++;
    if (s->ca_phase == A5K_CA_IDLE && !timer_pending(s->ca_t)) {
        timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + delay_ns);
    }
}

/* start the head of the queue, or (data phase) give the next strobe */
static void a5k_ca_cb(void *opaque)
{
    A5KMachineState *s = opaque;

    if (!s->gpio || !s->ca_qn) {
        return;
    }
    if (s->ca_phase == A5K_CA_IDLE && !s->ca_s2req && s->slot_b_due) {
        /*
         * frame mode and the CPU has clocked slot A: an edge now is its
         * slot B, and with p3.17 high it would abort it ("CamSioSnd InRel
         * H", RE_SUBMICRO_LINK.md 1.2).  Give slot B first.
         */
        qemu_set_irq(qdev_get_gpio_in(s->gpio, 3 * 32 + 17), 0);
        a5k_ca_strobe(s);
        timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  2 * SCALE_MS);
        return;
    }
    if (s->ca_phase == A5K_CA_IDLE) {
        s->ca_phase = A5K_CA_HDR;
        qemu_set_irq(qdev_get_gpio_in(s->gpio, 3 * 32 + 17), 1);
        /* header watchdog: strobe again if the CPU does not clock it */
        timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  5 * SCALE_MS);
    } else if (s->ca_phase == A5K_CA_HDR) {
        if (!s->ca_s2req && s->slot_b_due) {
            /* the CPU ran slot A meanwhile: back off, give slot B */
            s->ca_phase = A5K_CA_IDLE;
            qemu_set_irq(qdev_get_gpio_in(s->gpio, 3 * 32 + 17), 0);
            a5k_ca_strobe(s);
            timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      2 * SCALE_MS);
            return;
        }
        timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  5 * SCALE_MS);
    } else if (s->ca_phase == A5K_CA_DATA) {
        /*
         * strobe again until the data phase runs: the CPU starts it only
         * once its header-done handler has run (gate byte 0x43E62C18 ==
         * 3) and, for a poll, once the command is queued [H: retry period]
         */
        timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  2 * SCALE_MS);
    }
    a5k_ca_strobe(s);
}

static void a5k_ca_received(A5KMachineState *s, int cmd, const uint8_t *d,
                            int len);

static void a5k_ca_request(A5KMachineState *s);

static void a5k_ca_done(A5KMachineState *s)
{
    uint8_t cmd = s->ca_q[0].cmd;

    s->ca_qn--;
    memmove(&s->ca_q[0], &s->ca_q[1], s->ca_qn * sizeof(s->ca_q[0]));
    s->ca_phase = A5K_CA_IDLE;
    s->ca_pos = 0;
    timer_del(s->ca_t);
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 3 * 32 + 17), 0);
    if (s->ca_qn) {
        timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SCALE_MS);
    }
    if (cmd == 12 && s->ca_readout) {
        /* read-out of the previous frame sent: now answer a waiting S2REQ */
        s->ca_readout = false;
        if (s->ca_req_pending && s->ca_s2req) {
            a5k_ca_request(s);
        }
        s->ca_req_pending = false;
    }
}

/* true when the transfer belonged to the CA exchange */
static bool a5k_ca_xfer(A5KMachineState *s, int ch, uint8_t *buf, int len)
{
    if (ch != 3 || s->ca_phase == A5K_CA_IDLE || !s->ca_qn) {
        return false;
    }
    if (s->ca_phase == A5K_CA_HDR && len == 8) {
        uint16_t l = s->ca_q[0].dir == 2 ? 1 : s->ca_q[0].len;
        memset(buf, 0, 8);
        buf[1] = 3;
        buf[2] = s->ca_q[0].cmd;
        buf[3] = s->ca_q[0].dir;
        buf[4] = l;
        buf[5] = l >> 8;
        trace_a5k_ca_msg(s->ca_q[0].cmd, s->ca_q[0].dir, s->ca_q[0].len);
        if (l) {
            s->ca_phase = A5K_CA_DATA;
            s->ca_pos = 0;
            /* the data phase starts on the next p0.12 edge */
            timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      100 * SCALE_US);
        } else {
            a5k_ca_done(s);
        }
        return true;
    }
    if (s->ca_phase == A5K_CA_DATA && s->ca_q[0].dir == 2) {
        /* the CPU's queued payload (TX-only) */
        int cmd = s->ca_q[0].cmd;
        uint8_t d[128];
        int n = MIN(len, (int)sizeof(d));
        memcpy(d, buf, n);
        if (trace_event_get_state_backends(TRACE_A5K_CA_RX)) {
            GString *hex = qemu_hexdump_line(NULL, d, MIN(n, 32), 1, 0);
            trace_a5k_ca_rx(cmd, len, hex->str);
            g_string_free(hex, true);
        }
        a5k_ca_done(s);
        a5k_ca_received(s, cmd, d, n);
        return true;
    }
    if (s->ca_phase == A5K_CA_DATA) {
        int n = MIN(len, (int)sizeof(s->ca_q[0].data) - s->ca_pos);
        timer_del(s->ca_t);         /* the data phase is running */
        memset(buf, 0, len);
        if (n > 0) {
            memcpy(buf, s->ca_q[0].data + s->ca_pos, n);
        }
        s->ca_pos += len;
        if (s->ca_pos >= s->ca_q[0].len) {
            a5k_ca_done(s);
        } else {
            /* more segments: keep the strobe retry armed */
            timer_mod(s->ca_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      2 * SCALE_MS);
        }
        return true;
    }
    return false;
}

/*
 * Capture with flash (-M flash-prefire=on), docs/RE/flash/0002 "Capture-time
 * readiness", and flash/0003.  CaptureStartRes data[1] bit 0 = flash ready,
 * bits 6-7 = 1 = built-in flash; the engine then
 * answers with CaptureSettingNotfy data[1] bit 7 = prelight (mode 1..3) and
 * waits [V: static and live]:
 *   6 PrefireStartNotify ->, 7 PrefireStartRes <-, 9 PrefireEnableNotify ->,
 *   (prelight read-out) 8 MainfireValueNotify <-, then 2 and 10 as for an
 *   exposure without flash.
 * A pipeline step with readout type 3 takes another 9 after its 8.
 * PrefireStartNotify data[2] / [3] are the lowest and highest output code:
 * 0 and FF leave the range open [H: the real limits are not known].
 */
static void a5k_ca_exposure_info(A5KMachineState *s)
{
    /* FocalLengthNotify, PupilPositionNotify */
    a5k_ca_post(s, 2, 0, a5k_ca_room(0x53), SCALE_MS);
    a5k_ca_post(s, 10, 0, 10, SCALE_MS);
}

/* a CPU -> micro command arrived: the micro's next step */
static void a5k_ca_received(A5KMachineState *s, int cmd, const uint8_t *d,
                            int len)
{
    if (cmd == 1) {
        s->ca_raw_tv = 0;
        if (s->raw_exposure_reference && len == sizeof(s->ca_setting) &&
            d[1] == 0x02) {
            uint16_t tv = lduw_le_p(d + 2);

            if (tv >= CXD_AIF_RAW_TV_MIN && tv <= CXD_AIF_RAW_TV_MAX) {
                s->ca_raw_tv = tv;
            }
        }
        if (s->flash_prefire && len > 1 && (d[1] & 0x14)) {
            s->flash_drained = s->flash_recharge;   /* fires this frame */
        }
        if (s->flash_light) {
            /*
             * Output code without a prefire (later burst frames): byte 6
             * (docs/RE/flash/0003 section 4.2, D).  MainfireValueNotify
             * replaces it when the prefire runs.
             */
            s->flash_main = s->flash_prefire && len > 6 && (d[1] & 0x14) ?
                            d[6] : -1;
        }
        memcpy(s->ca_setting, d, MIN(len, (int)sizeof(s->ca_setting)));
        if (s->flash_prefire && len > 1 && (d[1] & 0x80)) {
            int slot = s->ca_qn;

            a5k_ca_post(s, 6, 0, a5k_ca_room(0x18), SCALE_MS);
            if (s->ca_qn > slot) {
                s->ca_q[slot].data[3] = 0xff;
            }
            a5k_ca_post(s, 7, 2, 4, SCALE_MS);
            return;
        }
        a5k_ca_exposure_info(s);
    } else if (cmd == 7) {
        if (len > 1) {
            cxd_opd_prefire(s->opd_dev, d[1]);
        }
        a5k_ca_post(s, 9, 0, a5k_ca_room(1), SCALE_MS);
        a5k_ca_post(s, 8, 2, 10, SCALE_MS);
    } else if (cmd == 8) {
        if (s->flash_light && s->flash_main >= 0 && len > 1) {
            s->flash_main = d[1];       /* MainfireValueNotify byte 1 */
        }
        a5k_ca_exposure_info(s);
    }
}

/*
 * CaptureSettingNotfy bytes 2..3 and 4..5 are the exposure the body asks the
 * micro for, as u16 LE in Sony's MakerNote units [V: 14 releases on stock,
 * docs/RE/emulator/RE_EMULATOR_FIDELITY.md 20.14]:
 *   Tv: time = 2^(16 - v / 256) s (= Exif ExposureTime and MakerNote 0x9405
 *       SonyExposureTime2, rec+0x118e),
 *   Av: F = 2^((v / 256 - 16) / 2) (the lens Info1 aperture code).
 */
#define A5K_CA_TV_MAX_NS (64 * NANOSECONDS_PER_SECOND)

static int64_t a5k_ca_exposure_ns(A5KMachineState *s)
{
    uint16_t tv = lduw_le_p(s->ca_setting + 2);
    double t;

    /*
     * -M ca-exposure-hold=on: the rear curtain closes after the requested
     * time.  0 (no setting yet, or BULB) keeps the fixed 10 ms [H].
     */
    if (!s->ca_exposure_hold || !tv) {
        return 10 * SCALE_MS;
    }
    t = exp2(16.0 - tv / 256.0) * NANOSECONDS_PER_SECOND;
    return MIN((int64_t)t, A5K_CA_TV_MAX_NS) + 2 * SCALE_MS;
}

/*
 * Main flash light in the still RAW (-M flash-light=on, needs flash-prefire
 * and a raw-source), docs/RE/flash/0003 section 14.  The output code is
 * 0x90 - M / 32 with M in 1/256 EV below the largest output, so the light
 * grows by 2^(code / 8) [D: 0003 section 5.3].  Its absolute scale is the
 * prefire scene constant of the metering model (cxd90014-opd flash-level,
 * the cell level a code-0 flash adds to a mid-grey subject at the open
 * aperture) [H: model unit, no camera measurement].  Relative to a correct
 * exposure of the fixture (still cell level 344 = the flash target
 * 0x0003006A +0x08 = 0x56 x 4, 0003 section 5.3), each RAW sample gains
 *   flash-level x 2^(code / 8) x iris transmission / 344
 * times its own scene value, whatever the shutter time; ISO gain is not in
 * the fixture [H].  Light from the prefire and the red-eye flashes is not
 * added: the prefire falls in its own frames.  Rear sync fires in the last
 * frame period of the exposure; one RAW frame with a still scene is the
 * same picture.  The values sent to the micro (and so Exif and the
 * MakerNote) do not change.
 */
#define A5K_FLASH_TARGET 344.0

static void a5k_flash_light(A5KMachineState *s)
{
    double gain = 0;

    if (s->flash_main >= 0) {
        uint32_t level = s->opd_dev ?
            object_property_get_uint(OBJECT(s->opd_dev), "x-flash-level",
                                     &error_abort) : 0;

        gain = level * exp2(s->flash_main / 8.0) / A5K_FLASH_TARGET *
               (s->lens_dev ? a5k_lens_transmission(s->lens_dev) : 1.0);
    }
    trace_a5k_flash_light(s->flash_main, (uint32_t)MIN(gain * 1e4, 4e9),
                          qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
    cxd_aif_raw_flash(s->still_aif, gain);
    s->flash_main = -1;
}

/*
 * -M ca-exposure-data=on: the CaptureDataComm payload (cmd 5, 0x608 bytes)
 * from the modelled state (docs/RE/emulator/RE_EMULATOR_FIDELITY.md 20.16).
 * Readers in av-cam 1.10 [V: static]:
 *   +0x10..0x13  AF points used, only when the lens system word 0x43EA84A4
 *                is 2 (43A6333E); 0x940E from +0x20, 0x4B0 bytes, same
 *                condition (43A6377E).  Not an E-mount lens: left zero.
 *   +0x17..0x1F  exposure-control feedback (4380CF44 -> 0x43E4DF72..76,
 *                0x43E7222A..30, then the EC record 0x43DD9364 at the next
 *                release, 4380BDD0); meaning unknown, left zero.
 *   +0x20..0x4F  MakerNote 0x9406 bytes 1..0x30 after the 02 (43A91560);
 *                battery data (ExifTool Tag9406), source unknown, zero.
 *   +0x50..0x14F MakerNote 0x9050 bytes 0..0xFF (43A7D228).  Filled here,
 *                offsets of ExifTool Tag9050a:
 *     0x31 FlashStatus: bits 7:6 the flash class the micro sent in
 *          CaptureStartRes byte 1 (1 = built-in), bit 0 fired (the
 *          setting's fire bits 0x14) [H: same encoding as ExifTool's list]
 *     0x32, 0x4C ShutterCount, ShutterCount2: exposures run this session [H:
 *          the real count lives in the micro]
 *     0x3A SonyExposureTime: the setting's Tv (the time the micro holds the
 *          shutter with ca-exposure-hold)
 *     0x3C SonyFNumber: the aperture the lens reports, else the setting's Av
 *     0x3F, 0x67 ReleaseMode2: setting byte 7, the engine's shot type
 *          (+0x1C8, 4385E73C), the same code as the body's own ReleaseMode2
 *     0x51 SonyDateTime2: the micro's clock (UTC), yy mm dd hh mm ss
 *   The shutter curtain words (0x20) and the serial number (0x7C) stay zero.
 */
static void a5k_ca_capture_data(A5KMachineState *s, uint8_t *d)
{
    uint8_t *m = d + 0x50;
    uint16_t av = s->lens_dev ? a5k_lens_av(s->lens_dev) : 0;
    uint8_t flash = 0;

    if (s->flash_prefire) {
        flash = 0x40 | ((s->ca_setting[1] & 0x14) == 0x14);
    }
    m[0x31] = flash;
    stl_le_p(m + 0x32, s->ca_shutter_count);
    memcpy(m + 0x3a, s->ca_setting + 2, 2);
    if (av) {
        stw_le_p(m + 0x3c, av);
    } else {
        memcpy(m + 0x3c, s->ca_setting + 4, 2);
    }
    m[0x3f] = s->ca_setting[7];
    stl_le_p(m + 0x4c, s->ca_shutter_count);
    a5k_rtc_now(s, m + 0x51);
    m[0x67] = s->ca_setting[7];
}

/* the exposure sequence the micro runs after ExposureReady */
static void a5k_ca_exp_cb(void *opaque)
{
    A5KMachineState *s = opaque;

    trace_a5k_ca_exp(s->ca_exp_step);
    switch (s->ca_exp_step++) {
    case 0:     /* shutter about to open: "ExpBefore" */
        qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 16), 1);
        timer_mod(s->ca_exp_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  2 * SCALE_MS);
        break;
    case 1:     /* exposure started: "ExpStartComp" */
        qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 16), 0);
        timer_mod(s->ca_exp_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  a5k_ca_exposure_ns(s));
        break;
    case 2:     /* shutter closed */
        s->ca_shutter_count++;
        if (s->raw_exposure_reference && s->still_aif) {
            cxd_aif_raw_exposure_end(s->still_aif, s->ca_raw_tv);
            s->ca_raw_tv = 0;
        }
        if (s->flash_light && s->still_aif) {
            a5k_flash_light(s);
        }
        s->ca_readout = true;
        a5k_ca_post(s, 3, 0, 10, SCALE_US);
        break;
    }
}

/* p7.15 = ExposureReady, p7.13 = ImageRead (CPU outputs) */
static void a5k_ca_line(void *opaque, int n, int level)
{
    A5KMachineState *s = opaque;

    trace_a5k_ca_line(n, level);
    if (n == 15 && level && s->ca_s2req) {
        s->ca_exp_step = 0;
        timer_mod(s->ca_exp_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  SCALE_MS);
    }
    if (n == 13 && level) {
        /* image read-out started: CaptureDataComm, EBCCalcNotify */
        int slot = s->ca_qn;

        a5k_ca_post(s, 5, 0, 0x608, SCALE_MS);
        if (s->ca_exposure_data && s->ca_qn > slot) {
            a5k_ca_capture_data(s, s->ca_q[slot].data);
        }
        a5k_ca_post(s, 12, 0, a5k_ca_room(14), SCALE_MS);
    }
}

/* p10.3 = S2REQ (CPU output, CAIF CaptureRequest) */
static void a5k_ca_request(A5KMachineState *s)
{
    /*
     * CaptureStartRes (accepted), then fetch CaptureSettingNotfy.
     * Payload lengths: a5k_ca_room().
     */
    int slot = s->ca_qn;

    s->ca_raw_tv = 0;
    a5k_ca_post(s, 0, 0, a5k_ca_room(15), SCALE_MS);
    if (s->flash_prefire && s->ca_qn > slot) {
        s->ca_q[slot].data[1] = 0x40 | (s->flash_up && !a5k_flash_busy(s));
    }
    a5k_ca_post(s, 1, 2, 22, SCALE_MS);
}

static void a5k_ca_s2req(void *opaque, int n, int level)
{
    A5KMachineState *s = opaque;

    trace_a5k_ca_s2req(level, s->ca_s2req, s->ca_qn, s->ca_phase);
    if (!!level == s->ca_s2req) {
        return;
    }
    s->ca_s2req = level;
    if (level) {
        if (s->ca_readout) {
            /*
             * The next frame's request came before this frame's read-out
             * data (a burst: the engine raises S2REQ again right after
             * ExposureEndNotify).  Both capture jobs read one mailbox and
             * RcvEvent() drops a command it does not expect, so the
             * read-out job would get CaptureStartRes instead of
             * CaptureDataComm and use a NULL data pointer (43A8B554 stage
             * 6).  The micro answers the new request after the read-out.
             */
            s->ca_req_pending = true;
        } else {
            a5k_ca_request(s);
        }
    } else {
        s->ca_req_pending = false;
        if (s->ca_phase == A5K_CA_IDLE) {
            /* request withdrawn: drop what was queued for it */
            int j = 0;
            for (int i = 0; i < s->ca_qn; i++) {
                if (s->ca_q[i].cmd > 1) {
                    s->ca_q[j++] = s->ca_q[i];
                }
            }
            s->ca_qn = j;
            if (!j) {
                timer_del(s->ca_t);
            }
            if (!s->ca_readout) {
                timer_del(s->ca_exp_t);
            }
        }
    }
}

#define A5K_SLOT_B_NS   (1 * SCALE_MS)      /* slot A -> strobe, hypothesis */

static void a5k_submicro_xfer(void *opaque, int ch, uint8_t *buf, int len)
{
    if (a5k_ca_xfer(opaque, ch, buf, len)) {
        return;
    }
    A5KMachineState *s = opaque;
    uint8_t out[256];

    if (len < 128 || !s->submicro_frames) {
        memset(buf, 0, len);            /* 8-byte header phase: nothing */
        return;
    }
    /* buf holds the CPU's TX packet(s) until it is overwritten below */
    s->slot_b_due = len == 128 && buf[0] != 0x31;
    if (s->submicro_wait_cpu && buf[0] != 0x31) {
        /*
         * The first slot-A transfer can precede av-cam's link restart.
         * Allow its callbacks to settle before driving the first edge.
         * See RE_EMULATOR_FIDELITY.md section 19.3.
         */
        s->submicro_wait_cpu = false;
        s->submicro_step = 0;
        timer_mod(s->submicro_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  500 * SCALE_MS);
    }
    if (buf[0] == 0x31) {
        a5k_submicro_slot_b(s, buf, out);
    } else {
        a5k_rtc_tx(s, buf);
        a5k_submicro_slot_a(s, buf, out);
        if (len == 128 && s->submicro_run && !s->submicro_step &&
            !s->ca_s2req && s->ca_phase == A5K_CA_IDLE) {
            /*
             * The micro answers every slot A with its strobe for slot B, so
             * the CPU gets one slot B per V (RE_SUBMICRO_LINK.md 1.4).  The
             * engine's per-V jobs wait for it (flag 0x1A bit 0x10).  With one
             * slot B per 50 ms, two of three jobs ran a V late and the
             * shutter notice 0x2014 stopped for up to 30 s
             * (RE_SUBMICRO_LINK.md section 7).
             */
            timer_mod(s->submicro_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      A5K_SLOT_B_NS);
        }
    }
    if (len > 128) {
        /* 256-byte exchange: slot A followed by slot B */
        a5k_submicro_slot_b(s, buf + 128, out + 128);
    }
    memcpy(buf, out, MIN(len, 256));
}

static void a5k_submicro_tick(void *opaque)
{
    A5KMachineState *s = opaque;
    if (!s->gpio) {
        return;
    }
    /* p0.12 must be LOW when the engine tick samples it, otherwise the CPU
     * skips its slot-A exchange ("FrtComSkip"): give a 1 ms strobe after
     * each slot A, or after 49 ms without one (each edge is a link
     * event 0; the trailing one is ignored in the states it lands in). */
    if (s->ca_s2req || s->ca_phase != A5K_CA_IDLE) {
        /* command mode (S2REQ high): only the CA exchange strobes */
        timer_mod(s->submicro_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  50 * SCALE_MS);
        return;
    }
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 3 * 32 + 17), 0); /* request low */
    s->submicro_run = true;
    s->submicro_step ^= 1;
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 12), s->submicro_step);
    timer_mod(s->submicro_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (s->submicro_step ? SCALE_MS : 49 * SCALE_MS));
}

/*
 * Camera buttons from the host keyboard (QEMU window or HMP "sendkey").
 * Wiring from input.ko's key table (Backup 0x1120000, docs/RE/emulator/RE_INPUT_I2C_POWER.md
 * section 7); Sony key codes named by libObj's key-name table (file 0xEE1078:
 * {code, "KEY_TACT_..."}) and mapped to event0 codes by libInputServant
 * (0x3364: 0x03->103, 0x30->108, 0x1AF->106, 0x15->105, 0x1AC->232, ...):
 *   ADC ch 0x0D (= unit 1 ch 1) control-wheel resistor ladder, pressed bands
 *     0..91 ENTER (0x1AC), 92..273 UP (0x03), 274..439 LEFT (0x15),
 *     440..599 DOWN (0x30), 600..772 RIGHT (0x1AF); released = 1023
 *   ADC ch 0x0C (= unit 1 ch 0) 0..91 DELETE (0x1F8)
 *   ADC ch 0x0F (= unit 1 ch 3) zoom lever, one key 0x1BF whose value is
 *     the band: 80..244 = 2, 245..358 = 0x8002, 359..442 = 0x8001,
 *     443..514 = 1, 515..1023 = 0 (centre).  Reading 1/2 = tele slow/fast,
 *     0x8001/0x8002 = wide slow/fast [? sign bit = wide, not verified]
 *   GPIO P10.10 active low = STARTSTOP (0x1F0, the MOVIE button)
 *   sub-micro slot A byte 28 bit 2 MENU (0x1AB), bit 1 PLAY (0x1F7)
 *   GPIO p0.1/p0.11 S1 (0x1F1), p1.5/p0.13 S2 (0xA7), all active low
 * Host keys: arrows, Enter = centre, M = MENU, P = PLAY, O = power lever,
 * Delete/Backspace = delete, R = MOVIE, H = panel flip, T/W = zoom
 * tele/wide (slow; with Shift held = fast), S = shutter half press,
 * Shift+S or S+Space = full.
 * Band mid-points are used.
 */
static void a5k_adc_key(A5KMachineState *s, int ch, int qcode, bool down,
                        int level)
{
    if (!s->adc[1]) {
        return;
    }
    if (down) {
        s->adc_key[ch] = qcode;
        cxd90014_adc_set(s->adc[1], ch, level);
    } else if (s->adc_key[ch] == qcode) {
        s->adc_key[ch] = 0;
        cxd90014_adc_set(s->adc[1], ch, 1023);
    }
}

/*
 * Shutter: S1 (half) = p0.1 + p0.11, S2 (full) = p1.5 + p0.13, active low
 * (see hw/gpio/cxd90014_gpio.c reset).  Each switch drives both of its
 * interrupt lines [? two lines per switch inferred from av-cam's IRQ set].
 */
static void a5k_shutter(A5KMachineState *s, bool s1, bool s2)
{
    if (!s->gpio) {
        return;
    }
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 1), !s1);
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 11), !s1);
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 1 * 32 + 5), !s2);
    qemu_set_irq(qdev_get_gpio_in(s->gpio, 0 * 32 + 13), !s2);
}

static void a5k_power_on(A5KMachineState *s, const char *why);

/*
 * Power lever (host key O, RE_REBOOT.md B.5, B.7 step 4): each key-down
 * flips the slide switch; key-up is ignored.  While on, ON -> OFF lets the
 * firmware power off by itself (factor 7); while off, OFF -> ON powers on.
 */
static void a5k_power_lever(A5KMachineState *s)
{
    s->lever_on = !s->lever_on;
    a5k_submicro_front_key(s, A5K_LEVER_BIT, s->lever_on);
    info_report("sony-a5000: power lever %s", s->lever_on ? "ON" : "OFF");
    if (s->powered_off && s->lever_on) {
        a5k_power_on(s, "power lever");
    }
}

/*
 * While off the SoC is unpowered and only the micro watches its wake
 * sources.  After an idle power save (factor 8/9, the Backup 0x28000F list
 * with wake mask Backup 0x28000A = 81 FF FE) the micro also wakes on keys:
 * hypothesis: S (shutter), M (MENU) and P (PLAY), the minimal set backed by
 * upm's BF_KEY_RELEASE_APO / MENU_APO / PLAY_APO boot factors; the mask bit
 * meaning is not decoded (RE_REBOOT.md B.2, B.7 step 5).  After a lever off
 * (mask 81 81 81) only the lever wakes it.  Returns true when the key is
 * consumed (never forwarded to the unpowered SoC).
 */
static bool a5k_off_key(A5KMachineState *s, int qcode, bool down)
{
    int f = s->off_info_valid ? s->off_info[A5K_OFF_FACTOR] : -1;

    if (!s->powered_off) {
        return false;
    }
    if (down && s->lever_on && (f == 8 || f == 9) &&
        (qcode == Q_KEY_CODE_S || qcode == Q_KEY_CODE_M ||
         qcode == Q_KEY_CODE_P)) {
        a5k_power_on(s, qcode == Q_KEY_CODE_S ? "shutter" :
                        qcode == Q_KEY_CODE_M ? "MENU" : "PLAY");
    }
    return true;
}

static void a5k_key_event(DeviceState *dev, QemuConsole *src,
                          InputEvent *evt)
{
    A5KMachineState *s = A5K_MACHINE(qdev_get_machine());
    InputKeyEvent *key = evt->u.key.data;
    int qcode = qemu_input_key_value_to_qcode(key->key);
    bool down = key->down;

    if (qcode == Q_KEY_CODE_O) {
        if (down) {
            a5k_power_lever(s);
        }
        return;
    }
    if (qcode == Q_KEY_CODE_SHIFT || qcode == Q_KEY_CODE_SHIFT_R) {
        s->key_shift = down;
        return;
    }
    if (a5k_off_key(s, qcode, down)) {
        return;
    }
    switch (qcode) {
    case Q_KEY_CODE_S:
    case Q_KEY_CODE_SPC:
        if (qcode == Q_KEY_CODE_S) {
            if (down && !s->key_shutter_s) {
                s->key_shutter_shift_s = s->key_shift;
            }
            s->key_shutter_s = down;
        } else {
            s->key_shutter_space = down;
        }
        /* Releasing either host key must leave the other switch held. */
        a5k_shutter(s, s->key_shutter_s || s->key_shutter_space,
                    s->key_shutter_space ||
                    (s->key_shutter_s && s->key_shutter_shift_s));
        break;
    case Q_KEY_CODE_BRACKET_RIGHT:
    case Q_KEY_CODE_BRACKET_LEFT:
        /* control wheel: ] = CW (event0 525), [ = CCW (526); Shift = x4 */
        if (down && s->jog) {
            int n = s->key_shift ? 4 : 1;
            cxd90014_jog_step(s->jog,
                              qcode == Q_KEY_CODE_BRACKET_RIGHT ? n : -n);
        }
        break;
    case Q_KEY_CODE_T:
        /* tele: ADC value 0x8001/0x8002 -> event0 610 (docs/RE/emulator/RE_WHEEL_ZOOM_DATE.md 2.3) */
        a5k_adc_key(s, 3, qcode, down, s->key_shift ? 301 : 400);
        break;
    case Q_KEY_CODE_W:
        /* wide: ADC value 1/2 -> event0 611 */
        a5k_adc_key(s, 3, qcode, down, s->key_shift ? 162 : 478);
        break;
    case Q_KEY_CODE_RET:
    case Q_KEY_CODE_KP_ENTER:
        a5k_adc_key(s, 1, qcode, down, 45);
        break;
    case Q_KEY_CODE_UP:
        a5k_adc_key(s, 1, qcode, down, 182);
        break;
    case Q_KEY_CODE_LEFT:
        a5k_adc_key(s, 1, qcode, down, 356);
        break;
    case Q_KEY_CODE_DOWN:
        a5k_adc_key(s, 1, qcode, down, 520);
        break;
    case Q_KEY_CODE_RIGHT:
        a5k_adc_key(s, 1, qcode, down, 686);
        break;
    case Q_KEY_CODE_DELETE:
    case Q_KEY_CODE_BACKSPACE:
        a5k_adc_key(s, 0, qcode, down, 45);
        break;
    case Q_KEY_CODE_M:
        a5k_submicro_front_key(s, 2, down);
        break;
    case Q_KEY_CODE_P:
        a5k_submicro_front_key(s, 1, down);
        break;
    case Q_KEY_CODE_F:
        /* flash head: each key-down flips it up / down (a slide-like switch) */
        if (down) {
            s->flash_up = !s->flash_up;
            a5k_submicro_front_key(s, A5K_FLASH_DOWN_BIT, !s->flash_up);
            info_report("sony-a5000: flash %s", s->flash_up ? "up" : "down");
        }
        break;
    case Q_KEY_CODE_H:
        if (down && !s->key_panel && s->gpio) {
            /* input.ko maps PANEL_ARM_DET (0x70a6) to active-low P5.2. */
            s->panel_flipped = !s->panel_flipped;
            qemu_set_irq(qdev_get_gpio_in(s->gpio, 5 * 32 + 2),
                         !s->panel_flipped);
        }
        s->key_panel = down;
        break;
    case Q_KEY_CODE_R:
        if (s->gpio) {
            qemu_set_irq(qdev_get_gpio_in(s->gpio, 10 * 32 + 10), !down);
        }
        break;
    default:
        break;
    }
}

static const QemuInputHandler a5k_key_handler = {
    .name  = "sony-a5000 buttons",
    .mask  = INPUT_EVENT_MASK_KEY,
    .event = a5k_key_event,
};

/* ---- per-reset boot (a legacy reset handler; it is registered before
 * rom_reset, so it must not write into ROM blobs) ---- */

#define A5K_LOADER_DESC     0x80027000ULL
#define A5K_DESC_MAGIC      0x424b3541      /* "A5KB" */
/*
 * Optional descriptor extension (words 5..7): {"A5KX", kdst, idst}.
 * Stage 1 writes it when it boots an image whose load addresses are not
 * the normal ones -- the updater core on nflasha1 (/boot/loadaddr.txt
 * "0x81528000,0x80628000": a zImage entered at its load address, cramfs
 * initrd at 0x80628000).  See docs/RE/emulator/RE_UPDATER_BOOT.md.
 */
#define A5K_DESC_XMAGIC     0x584b3541      /* "A5KX" */
#define A5K_STUB_ENTRY_LIT  (A5K_STUB_ADDR + A5K_STUB_ENTRY * 4)
#define A5K_SMP_MBOX        0xC0005010ULL

/*
 * Reset kinds (docs/RE/emulator/RE_REBOOT.md section 4.1, docs/RE/emulator/RE_WARM_RESUME.md 3).
 * A SoC reset (SYSCTL +0x44, WDT, HMP system_reset) keeps the DDR contents.
 * A cold power-on by the sub-micro (power cycle, or power-on after a cold
 * off) loses them, so a5k_boot_reset clears all of DDR and IRAM before
 * rom_reset restores the ROM blobs (zero stands in for the undefined
 * content after power loss).  A HOT power-on after a warm off keeps DDR
 * (self-refresh) and only loses IRAM.
 */
enum {
    A5K_RESET_SOC = 0,
    A5K_RESET_POWER,
    A5K_RESET_HOT,      /* power-on after a warm off: DDR kept (RE_WARM_RESUME) */
};

#define A5K_IRAM_BASE       0xC0000000ULL
#define A5K_IRAM_SIZE       (16 * MiB)
#define A5K_GPIO_BASE       0xF2910000ULL
#define A5K_POFF_PIN        10      /* p0.10, cfg.poff=0,10 */
#define A5K_POFF_DELAY_MS   100     /* hypothesis: lets the wfi loop settle */

static void a5k_dump_sa_tx(const char *what, const uint8_t *f)
{
    for (int o = 0; o < 64; o += 16) {
        info_report("sony-a5000: slot-A TX %s +0x%02x: %02x %02x %02x %02x "
                    "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
                    "%02x", what, o, f[o], f[o + 1], f[o + 2], f[o + 3],
                    f[o + 4], f[o + 5], f[o + 6], f[o + 7], f[o + 8],
                    f[o + 9], f[o + 10], f[o + 11], f[o + 12], f[o + 13],
                    f[o + 14], f[o + 15]);
    }
}

/*
 * What the sub-micro does on the p0.10 drop (docs/RE/emulator/RE_REBOOT.md B.4): with
 * poff=auto (default) it follows the latched off data, +0x15 == 0x20 = power
 * cycle (SWITCH_MODE factor 13, UI reset factor 20), anything else = stay
 * off (idle power save factor 8, power lever factor 7, battery, heat, ...);
 * no off data latched = stay off [? micro default, never observed].
 * poff=restart / poff=off force one of the two.
 */
enum {
    A5K_POFF_AUTO = 0,
    A5K_POFF_RESTART,
    A5K_POFF_OFF,
};

static int a5k_off_factor(A5KMachineState *s)
{
    return s->off_info_valid ? s->off_info[A5K_OFF_FACTOR] : -1;
}

static void a5k_poff_cycle(void *opaque)
{
    A5KMachineState *s = opaque;

    info_report("sony-a5000: sub-micro power cycle (factor %d)",
                a5k_off_factor(s));
    s->reset_kind = A5K_RESET_POWER;
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

/*
 * Camera off = suspended VM: the vCPUs stop, QEMU keeps running, and the
 * input layer still delivers key events (ui/input.c accepts RUNNING and
 * SUSPENDED), so the micro model below can watch its wake sources.  A
 * wakeup (power lever, APO wake key, HMP system_wakeup) runs
 * a5k_power_wakeup, which powers the SoC up: after a warm off (type 27,
 * sus_error 0) with warm-resume=on a HOT resume from the kept DDR image
 * (docs/RE/emulator/RE_WARM_RESUME.md 3.1, 3.2), otherwise like the power cycle: DDR and
 * IRAM cleared, cold boot.
 */
static void a5k_power_off(A5KMachineState *s)
{
    const uint8_t *o = s->off_info;

    if (s->off_info_valid) {
        info_report("sony-a5000: sub-micro power off (factor %d, %s, wake "
                    "%02x %02x %02x)", o[A5K_OFF_FACTOR],
                    (o[A5K_OFF_WARM] & 1) ? "warm" : "cold", o[A5K_OFF_WAKE],
                    o[A5K_OFF_WAKE + 1], o[A5K_OFF_WAKE + 2]);
    } else {
        info_report("sony-a5000: sub-micro power off (factor -1, no off "
                    "data)");
    }
    /*
     * Warm off (+0x1B bit 0) with pm.sus_error == 0: the micro keeps DDR
     * powered (the IRAM code left it in self-refresh) and the bootloader
     * will resume from it (docs/RE/emulator/RE_WARM_RESUME.md 1.3, 3.1).  sus_error is
     * the bootloader's check; it is read here and again at power-on.
     */
    s->dram_retained = false;
    if (s->warm_resume && s->off_info_valid && (o[A5K_OFF_WARM] & 1)) {
        uint32_t sus_error = ldl_le_phys(&address_space_memory,
                                         A5K_HANDOFF_SUS_ERR);
        s->dram_retained = sus_error == 0;
        info_report("sony-a5000: warm off, sus_error %u: DDR %s", sus_error,
                    s->dram_retained ? "kept (self-refresh)" : "dropped");
    }
    s->powered_off = true;
    /*
     * The SoC watchdog is in the SoC's power domain: off with the camera.
     * The kernel leaves it running into the off (the armed watchdog,
     * RE_EMULATOR_FIDELITY.md 18), and the virtual clock keeps running
     * while off (a5k_power_suspended), so a live model would reset the
     * "off" camera 0.5 s later.  The power-on reset rebuilds it anyway.
     */
    if (s->wdt) {
        device_cold_reset(s->wdt);
    }
    qemu_system_suspend_request();
}

static void a5k_power_on(A5KMachineState *s, const char *why)
{
    if (!s->powered_off) {
        return;
    }
    info_report("sony-a5000: sub-micro power on (%s)", why);
    qemu_system_wakeup_request(QEMU_WAKEUP_REASON_OTHER, NULL);
}

/*
 * pause_all_vcpus() (qemu_system_suspend) also stops QEMU_CLOCK_VIRTUAL
 * timers.  The sub-micro stays alive while the SoC is off, and so must
 * the host input path: HMP sendkey releases a key and sends the next one
 * from a QEMU_CLOCK_VIRTUAL timer (ui/input.c qemu_input_queue_delay), so
 * with the clock stopped only the first key press of an off period would
 * ever arrive.  Keep the virtual clock running while off; the vCPUs stay
 * paused, and the power-on reset rebuilds every SoC device anyway.
 */
static void a5k_power_suspended(Notifier *n, void *data)
{
    A5KMachineState *s = container_of(n, A5KMachineState, suspend);

    if (s->powered_off) {
        qemu_clock_enable(QEMU_CLOCK_VIRTUAL, true);
    }
}

static bool a5k_ddr_range(uint32_t pa, uint32_t len);

/*
 * The hand-off page is the preload= ROM blob, and rom_reset runs after
 * a5k_boot_reset, so a reset would put the factory page back over the live
 * one (resume vector, sus_error, RTC word).  For a HOT power-on the live page
 * goes into the blob; the factory copy is put back before any other reset
 * (docs/RE/emulator/RE_WARM_RESUME.md 3.2 step 3).
 */
static void a5k_handoff_keep_live(A5KMachineState *s)
{
    uint8_t *blob = rom_ptr(A5K_HANDOFF_PAGE, A5K_HANDOFF_SIZE);

    if (!blob) {
        return;                 /* no preloaded page: nothing overwrites it */
    }
    if (!s->handoff_pristine) {
        s->handoff_pristine = g_memdup2(blob, A5K_HANDOFF_SIZE);
    }
    address_space_read(&address_space_memory, A5K_HANDOFF_PAGE,
                       MEMTXATTRS_UNSPECIFIED, blob, A5K_HANDOFF_SIZE);
    s->handoff_live = true;
}

static void a5k_handoff_restore(A5KMachineState *s)
{
    uint8_t *blob = rom_ptr(A5K_HANDOFF_PAGE, A5K_HANDOFF_SIZE);

    if (s->handoff_live && blob && s->handoff_pristine) {
        memcpy(blob, s->handoff_pristine, A5K_HANDOFF_SIZE);
    }
    s->handoff_live = false;
}

/*
 * Bootloader stand-in for the HOT decision [? the bootloader is not in the
 * update package; RE_WARM_RESUME.md 2.1, 2.2]: resume only with sus_error 0
 * and a resume vector inside DDR, else boot cold.
 */
static bool a5k_hot_resume_ok(A5KMachineState *s)
{
    uint32_t entry = ldl_le_phys(&address_space_memory, A5K_HANDOFF_RESUME);
    uint32_t sus_error = ldl_le_phys(&address_space_memory,
                                     A5K_HANDOFF_SUS_ERR);

    if (sus_error || !a5k_ddr_range(entry, 4) || (entry & 3)) {
        info_report("sony-a5000: HOT resume refused (resume vector 0x%08x, "
                    "sus_error %u), cold boot", entry, sus_error);
        return false;
    }
    s->hot_entry = entry;
    return true;
}

/*
 * Bootloader duty on a HOT power-on: present loader boot mode 2 (HOT) in the
 * RAM copy of Backup.bin (prop 0x0051000F, loader-owned, attr 0x02;
 * RE_REBOOT.md B.5, RE_USERLAND_SUBCPU.md).  The stage-1 loader writes 1
 * (COLD) into the same RAM copy for its cold boot (loader.sh `a5kcopy
 * -bkset 0x0051000f 01`), and DDR keeps that across the warm off.  upm's
 * k_upm_resume re-reads the boot factor (k_upm_setup_boot_factor: mode 2 ->
 * resume kind 4), im.elf passes the kind to every module's .res
 * (0x920152 handler, global 0x153DC); with the stale 1 libSyncAndroid's
 * SyncAndroid_res reloads and remounts /android/data/data although
 * SyncAndroid_sus already did, mount() fails with EBUSY and it aborts
 * im.elf (exception monitor on the console; RE_WARM_RESUME.md 2.2: "upm's
 * k_upm_resume re-reads the boot factor").
 * The image is found as the loaders find it: word 0 = its own PA, "BK4\0" /
 * "BK2\0" at +0x0C (0x82EC0000 for the unit's file; layout in
 * provision/a5kcopy.c).  The header checksum (+0x20, byte sum) is adjusted
 * by the delta, as a5kcopy -bkset does.
 */
#define A5K_BK_LDR_BOOT_MODE    0x0051000F
#define A5K_LDR_BOOT_MODE_HOT   2
#define A5K_LDR_BOOT_MODE_SS    11

static void a5k_backup_bootmode(uint8_t mode, const char *kind)
{
    AddressSpace *as = &address_space_memory;

    for (hwaddr pa = A5K_DDR_BASE; pa < A5K_DDR_BASE + A5K_DDR_SIZE;
         pa += 0x10000) {
        uint8_t m[4];

        if (ldl_le_phys(as, pa) != pa) {
            continue;
        }
        address_space_read(as, pa + 0x0c, MEMTXATTRS_UNSPECIFIED, m, 4);
        if (m[0] != 'B' || m[1] != 'K' || (m[2] != '4' && m[2] != '2') ||
            m[3]) {
            continue;
        }
        uint32_t ns = ldl_le_phys(as, pa + 0x10);
        uint32_t np = ldl_le_phys(as, pa + 0x14);
        uint32_t doff = ldl_le_phys(as, pa + 0x18);
        uint32_t dsz = ldl_le_phys(as, pa + 0x1c);
        uint32_t es = m[2] == '4' ? 6 : 5;
        uint32_t sub = A5K_BK_LDR_BOOT_MODE >> 16;
        uint32_t idx = A5K_BK_LDR_BOOT_MODE & 0xffff;
        uint64_t ptab = 0x100 + 6ull * ns;
        uint64_t total = (uint64_t)doff + dsz;

        if (sub >= ns || ptab + (uint64_t)es * np > doff ||
            total > 0x1000000) {
            break;
        }
        hwaddr se = pa + 0x100 + 6 * sub;
        uint32_t cnt = lduw_le_phys(as, se);
        uint32_t first = ldl_le_phys(as, se + 2);
        if (idx >= cnt || first + idx >= np) {
            break;
        }
        uint32_t ptr = ldl_le_phys(as, pa + ptab + es * (first + idx) +
                                   es - 4);
        uint32_t off = ptr & 0xffffff;
        if (ptr >> 24 != 1 || off < doff || off >= total) {
            break;
        }
        uint8_t old = ldub_phys(as, pa + off);
        if (old != mode) {
            uint32_t ck = ldl_le_phys(as, pa + 0x20);
            stb_phys(as, pa + off, mode);
            stl_le_phys(as, pa + 0x20, ck - old + mode);
        }
        info_report("sony-a5000: %s: Backup 0x%08x (loader boot mode) "
                    "%u -> %u in the RAM copy @0x%08" HWADDR_PRIx, kind,
                    A5K_BK_LDR_BOOT_MODE, old, mode, pa);
        return;
    }
    warn_report("sony-a5000: %s: Backup RAM copy not found, loader boot "
                "mode not presented", kind);
}

/*
 * GIC distributor configuration across a warm off (HOT power-on).
 * Sony's gic_cxd90014_suspend/_resume (vmlinux 0x4004F1C0 / 0x4004F214)
 * save and restore only GICD_ISENABLER0..7 and GICC_PMR, then set
 * GICD_CTLR = GICC_CTLR = 1 -- V (disassembly).  Nothing on the resume
 * path writes trigger types or priorities again: the only ICFGR writer
 * is gic_set_type from request_threaded_irq at driver init (gdb
 * watchpoint on ICFGR14: IRQ 232/233 VBUS/ID set to edge at boot) -- V.
 * A power-on-reset distributor therefore came back with every SPI
 * level-triggered and at priority 0, and the VBUS glue's change pulse
 * (GIC 232, nothing to acknowledge) was lost: no USB after a power-save
 * wake whenever fusb_start_control had run before the suspend
 * (docs/RE/emulator/RE_EMULATOR_FIDELITY.md section 17.1).  Model: the
 * distributor keeps its configuration (trigger type, priority, target)
 * through the warm off; enables, pending and active state and the
 * control registers come up reset, as the kernel's restore expects
 * [hypothesis: retention domain; consistent with the stock kernel
 * restoring only the enables].
 */
static void a5k_gic_keep(A5KMachineState *s)
{
    GICState *g = s->gic;

    for (int i = 0; i < GIC_MAXIRQ; i++) {
        s->gic_edge[i] = g->irq_state[i].edge_trigger;
        s->gic_target[i] = g->irq_target[i];
    }
    memcpy(s->gic_prio1, g->priority1, sizeof(s->gic_prio1));
    memcpy(s->gic_prio2, g->priority2, sizeof(s->gic_prio2));
    s->gic_kept = true;
}

static void a5k_gic_restore(A5KMachineState *s)
{
    GICState *g = s->gic;

    if (!s->gic_kept) {
        return;
    }
    for (int i = 0; i < GIC_MAXIRQ; i++) {
        g->irq_state[i].edge_trigger = s->gic_edge[i];
        g->irq_target[i] = s->gic_target[i];
    }
    memcpy(g->priority1, s->gic_prio1, sizeof(s->gic_prio1));
    memcpy(g->priority2, s->gic_prio2, sizeof(s->gic_prio2));
    s->gic_kept = false;
}

static void a5k_power_wakeup(Notifier *n, void *data)
{
    A5KMachineState *s = container_of(n, A5KMachineState, wakeup);

    if (!s->powered_off) {
        return;
    }
    s->powered_off = false;
    if (s->dram_retained && a5k_hot_resume_ok(s)) {
        a5k_handoff_keep_live(s);
        a5k_gic_keep(s);
        s->reset_kind = A5K_RESET_HOT;
    } else {
        s->reset_kind = A5K_RESET_POWER;
    }
    s->dram_retained = false;
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

/*
 * Power-off line p0.10 (RE_REBOOT.md 1.4 step 3, 4.4): the IRAM sleep code
 * at 0xC00200C8 writes 0xF2910048 = 0x400 (p0 output clear, from the
 * kernel's cfg.poff=0,10) and then loops on wfi; the sub-micro sees the line
 * drop and removes power.  With restart requested it powers the SoC up
 * again (power cycle), otherwise it stays off.
 */
static void a5k_poff_line(void *opaque, int n, int level)
{
    A5KMachineState *s = opaque;
    bool fall = s->poff_level && !level;
    bool restart;

    s->poff_level = level;
    if (!fall) {
        return;
    }
    /* r15 is only exact to the translation block: enough to tell IRAM */
    uint32_t pc = current_cpu ? ARM_CPU(current_cpu)->env.regs[15] : 0;
    info_report("sony-a5000: power-off line p0.10 low (pc ~0x%08x, "
                "off request 0x%02x)", pc, s->poff_req);
    if (s->sa_tx_boot_valid) {
        a5k_dump_sa_tx("at boot", s->sa_tx_boot);
    }
    if (s->sa_tx_valid) {
        a5k_dump_sa_tx("at off", s->sa_tx_last);
    }
    switch (s->poff_mode) {
    case A5K_POFF_RESTART:
        restart = true;
        break;
    case A5K_POFF_OFF:
        restart = false;
        break;
    default:
        restart = s->off_info_valid &&
                  s->off_info[A5K_OFF_NEXT] == A5K_OFF_NEXT_RESTART;
        break;
    }
    info_report("sony-a5000: sub-micro off decision: %s (poff=%s, off data "
                "%s, next 0x%02x, sus_error %u)",
                restart ? "power cycle" : "stay off",
                s->poff_mode == A5K_POFF_RESTART ? "restart" :
                s->poff_mode == A5K_POFF_OFF ? "off" : "auto",
                s->off_info_valid ? "latched" : "none",
                s->off_info_valid ? s->off_info[A5K_OFF_NEXT] : 0,
                ldl_le_phys(&address_space_memory, A5K_HANDOFF_SUS_ERR));
    if (restart) {
        timer_mod(s->poff_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  A5K_POFF_DELAY_MS * SCALE_MS);
    } else {
        a5k_power_off(s);
    }
}

/*
 * Bootloader stand-in: p0.10 is left driven high ("power hold") at power-on
 * [hypothesis: Linux never configures p0.10 (p0 dir = 0x40, out = 0x01 at
 * the shooting screen) yet the sleep code drives it low to power off, so it
 * must have been driven high before the kernel].  Runs after the device
 * reset cleared the GPIO latch.
 */
static void a5k_poff_hold(A5KMachineState *s)
{
    uint32_t bit = cpu_to_le32(1u << A5K_POFF_PIN);

    s->poff_level = 0;
    if (!s->gpio) {
        return;
    }
    address_space_write(&address_space_memory, A5K_GPIO_BASE + 0x44,
                        MEMTXATTRS_UNSPECIFIED, &bit, 4);   /* out set */
    address_space_write(&address_space_memory, A5K_GPIO_BASE + 0x04,
                        MEMTXATTRS_UNSPECIFIED, &bit, 4);   /* dir set */
}

/* sub-micro power-off / memory-read state (micro side, RE_REBOOT.md A.5) */
static void a5k_submicro_poff_reset(A5KMachineState *s)
{
    s->poff_req = 0;
    s->poff_ack_logged = false;
    s->sm_rd_pending = false;
    memset(s->sm_mem, 0, sizeof(s->sm_mem));
    s->sa_tx_valid = s->sa_tx_boot_valid = false;
    if (s->poff_t) {
        timer_del(s->poff_t);
    }
    /* capture handshake (CA model): nothing survives a power-off */
    s->ca_qn = 0;
    s->ca_phase = A5K_CA_IDLE;
    s->ca_readout = s->ca_req_pending = false;
    if (s->ca_t) {
        timer_del(s->ca_t);
        timer_del(s->ca_exp_t);
    }
}

static bool a5k_ddr_range(uint32_t pa, uint32_t len)
{
    return pa >= A5K_DDR_BASE && len <= A5K_DDR_SIZE &&
           pa - A5K_DDR_BASE <= A5K_DDR_SIZE - len;
}

/*
 * Bootloader load table preload (docs/RE/emulator/RE_RAW_DEVELOP.md §3.2,
 * RE_COLD_BOOT_MODE.md §3, §5.4).  Stage 1 copies the load-table rows of
 * Backup prop 0xFA0080 that lie inside a wbimem= region (sa_dfdet.bin ->
 * 0x9EC00000) and records them at A5K_PRELOAD_DESC {"A5KM", n, {start,
 * end} x n}.  The kernel's wbi_cmdline_parse_mem (0x4033B56C) would clear
 * every wbimem region above 0x80028000 while hand-off wbi_memclr
 * (0x800210E8) == 1, wiping the preloaded file; so for this boot the board
 * presents wbi_memclr = 0 and clears the other wbimem regions itself (their
 * content must not depend on what stage-1 Linux left in DDR).
 * hypothesis: what the real bootloader presents on a cold boot (no code).
 */
#define A5K_PRELOAD_DESC    0x80027040ULL
#define A5K_PRELOAD_MAGIC   0x4d4b3541      /* "A5KM" */
#define A5K_PRELOAD_MAX     8
#define A5K_HANDOFF_MEMCLR  0x800210E8ULL

static void a5k_wbimem_preload(A5KMachineState *s)
{
    AddressSpace *as = &address_space_memory;
    uint32_t d[2 + 2 * A5K_PRELOAD_MAX], zero = 0;
    const char *p = s->cmdline;
    uint8_t *blob;
    uint32_t n;

    address_space_read(as, A5K_PRELOAD_DESC, MEMTXATTRS_UNSPECIFIED, d,
                       sizeof(d));
    for (int i = 0; i < ARRAY_SIZE(d); i++) {
        d[i] = le32_to_cpu(d[i]);
    }
    n = d[1];
    if (d[0] != A5K_PRELOAD_MAGIC || !n || n > A5K_PRELOAD_MAX) {
        return;
    }
    address_space_write(as, A5K_PRELOAD_DESC, MEMTXATTRS_UNSPECIFIED, &zero,
                        4);
    while (p && (p = strstr(p, "wbimem=")) != NULL) {
        char *end;
        uint64_t size = strtoull(p + 7, &end, 0), addr;
        bool keep = false;

        p = end;
        if (*end != '@') {
            continue;
        }
        addr = strtoull(end + 1, &end, 0);
        p = end;
        if (addr <= 0x80028000 || !a5k_ddr_range(addr, size)) {
            continue;               /* the kernel skips these as well */
        }
        for (uint32_t i = 0; i < n; i++) {
            if (d[2 + 2 * i] <= addr + size - 1 && addr <= d[3 + 2 * i]) {
                keep = true;
            }
        }
        if (keep) {
            info_report("sony-a5000: wbimem 0x%" PRIx64 "@0x%" PRIx64
                        " preloaded by stage 1, kept", size, addr);
        } else {
            address_space_set(as, addr, 0, size, MEMTXATTRS_UNSPECIFIED);
        }
    }
    /* the hand-off page is a ROM blob (rom_reset runs after this handler):
     * patch the blob, a5k_handoff_restore puts the factory page back on
     * the next reset */
    blob = rom_ptr(A5K_HANDOFF_PAGE, A5K_HANDOFF_SIZE);
    if (blob) {
        if (!s->handoff_pristine) {
            s->handoff_pristine = g_memdup2(blob, A5K_HANDOFF_SIZE);
        }
        stl_le_p(blob + (A5K_HANDOFF_MEMCLR - A5K_HANDOFF_PAGE), 0);
        s->handoff_live = true;
    } else {
        address_space_write(as, A5K_HANDOFF_MEMCLR, MEMTXATTRS_UNSPECIFIED,
                            &zero, 4);
    }
    info_report("sony-a5000: stage 2 — wbi_memclr = 0, other wbimem "
                "regions cleared by the board");
}

/*
 * SS (WBI snapshot) boot (docs/RE/emulator/RE_WARM_RESUME.md 2.3, docs/RE/boot/0002):
 * the real camera, on a cold power-on with a valid WBI (DDR lost), does not
 * full-cold-boot vmlinux+initrd (boot mode 1).  The bootloader loads the
 * factory RAM snapshot (nflasha5, 1073 sections, lz77) into DDR and jumps to
 * the header resume vector 0x800523BC (boot mode 11 SS); the already-booted
 * kernel resumes in place in ~1 s.  Here the snapshot is supplied, already
 * decompressed, as a device-private directory (ram.bin + map.tsv rows
 * "offset pa va len", from tools/wbi.py); the bootloader's lz77 decompressor
 * is not reimplemented.  The snapshot BYTES are never committed; the path is
 * a runtime -M wbi-snapshot=DIR option.
 */
static void a5k_ssboot_load(A5KMachineState *s)
{
    AddressSpace *as = &address_space_memory;
    g_autofree char *mp = g_build_filename(s->wbi_snapshot, "map.tsv", NULL);
    g_autofree char *rp = g_build_filename(s->wbi_snapshot, "ram.bin", NULL);
    g_autoptr(GError) err = NULL;
    g_autoptr(GMappedFile) ram = g_mapped_file_new(rp, FALSE, &err);
    g_autofree char *mapdata = NULL;
    const uint8_t *rbuf;
    gsize rlen, maplen;
    char *save = NULL, *line;
    uint32_t nsec = 0, nskip = 0;
    uint64_t total = 0;

    if (!ram) {
        error_report("sony-a5000: wbi-snapshot: %s", err->message);
        exit(1);
    }
    rbuf = (const uint8_t *)g_mapped_file_get_contents(ram);
    rlen = g_mapped_file_get_length(ram);
    if (!g_file_get_contents(mp, &mapdata, &maplen, &err)) {
        error_report("sony-a5000: wbi-snapshot: %s", err->message);
        exit(1);
    }
    for (line = strtok_r(mapdata, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        uint64_t off, pa, va, len;

        if (sscanf(line, "%" SCNx64 " %" SCNx64 " %" SCNx64 " %" SCNx64,
                   &off, &pa, &va, &len) != 4) {
            continue;
        }
        if (off + len > rlen) {
            error_report("sony-a5000: wbi-snapshot: section 0x%" PRIx64
                         "@0x%" PRIx64 " past end of ram.bin (%zu B)",
                         len, off, (size_t)rlen);
            exit(1);
        }
        if (!a5k_ddr_range(pa, len)) {
            nskip++;                /* section outside DDR: skip */
            continue;
        }
        address_space_write(as, pa, MEMTXATTRS_UNSPECIFIED, rbuf + off, len);
        nsec++;
        total += len;
    }
    info_report("sony-a5000: WBI snapshot restored: %u sections, %" PRIu64
                " B to DDR (%u skipped) from %s", nsec, total, nskip,
                s->wbi_snapshot);

    /*
     * The NAND/MUMIN hand-off at 0x80000000 (and the Backup.bin RAM copy at
     * 0x82EC0000) are not in the snapshot: the bootloader builds them from
     * the NAND.  Here stage 1 has already done so (a5k_boot_reset runs the
     * snapshot at stage 1's hand-over), so nothing else is loaded.
     */
}

static void a5k_boot_reset(void *opaque)
{
    A5KMachineState *s = opaque;
    AddressSpace *as = &address_space_memory;
    uint32_t d[8];
    bool ext;

    bool hot = s->reset_kind == A5K_RESET_HOT;
    /*
     * Power-on kind, decided from the inputs the bootloader has
     * (docs/RE/emulator/RE_WARM_RESUME.md 2.1, RE_EMULATOR_FIDELITY.md
     * section 5).  The bootloader is not in the update package, so the rule
     * is inferred from the kernel side:
     *   HOT  - the sub-micro reported a warm off (off data +0x1B bit 0),
     *          pm.sus_error was 0 and the resume vector is valid; decided
     *          at the off / wake-up (a5k_power_off, a5k_hot_resume_ok).
     *   SS   - otherwise, if a valid WBI is present (wbi-snapshot=DIR stands
     *          in for the nflasha5 "WBI1" header check) and the previous
     *          run did not set pm.sus_error.  [inferred: sus_error as the SS
     *          veto; it is the kernel's "the off did not complete cleanly /
     *          a mode switch is pending" flag, set for SWITCH_MODE (updater)
     *          offs, which must reach stage 1.]
     *   COLD - otherwise: vmlinux + initrd via the stage-1 loader, which
     *          presents loader boot mode 1 itself (loader.sh).
     * pm.sus_error is read from the hand-off page before anything here
     * clears DDR (zero on the very first power-on: DDR starts empty).
     * Backup 0x0051000F is an output of the decision (the bootloader
     * writes the mode into the RAM copy, 2 = HOT, 11 = SS), not an input
     * [inferred, RE_WARM_RESUME.md 2.1 (e)].
     */
    uint32_t prev_sus_error = ldl_le_phys(as, A5K_HANDOFF_SUS_ERR);
    bool stage2 = ldl_le_phys(as, A5K_LOADER_DESC) == A5K_DESC_MAGIC;

    s->key_shutter_s = false;
    s->key_shutter_shift_s = false;
    s->key_shutter_space = false;
    s->ca_raw_tv = 0;
    s->flash_main = -1;

    /*
     * The SS boot runs in two steps, like the bootloader's own work: first
     * the NAND duties (stage 1: MUMIN hand-off at 0x80000000, the RAM copy
     * of Backup.bin at its header PA 0x82EC0000, the wbimem preloads), all
     * built from the CURRENT NAND -- the WBI snapshot leaves exactly those
     * regions out (map.tsv has no section over 0x82EC0000 or below
     * 0x80028000) -- then, at stage 1's hand-over, the snapshot sections
     * and the SS resume vector instead of vmlinux + initrd.  Without the
     * Backup copy backup.ko serves nothing after the resume and im.elf's
     * SystemImpl::initialize_setting asserts (Backup_nread(0x01700000) != 4,
     * RE_WARM_RESUME.md section 8 blocker 2).
     */
    if (!hot && !stage2) {
        s->ss_after_stage1 = s->wbi_snapshot && s->wbi_snapshot[0] &&
                             prev_sus_error == 0;
        if (s->wbi_snapshot && s->wbi_snapshot[0] && !s->ss_after_stage1) {
            info_report("sony-a5000: power-on: pm.sus_error %u vetoes the "
                        "SS boot, cold boot", prev_sus_error);
        }
    }

    if (hot) {
        /*
         * HOT power-on (docs/RE/emulator/RE_WARM_RESUME.md 3.2): DDR stayed in
         * self-refresh, only the SoC lost power.  IRAM is gone (rom_reset
         * then restores the bootloader's IRAM/SRAM data as on every
         * power-on); kernel, initrd, kemco and the loader descriptor are
         * not touched (the live kernel owns that memory).
         */
        address_space_set(as, A5K_IRAM_BASE, 0, A5K_IRAM_SIZE,
                          MEMTXATTRS_UNSPECIFIED);
        info_report("sony-a5000: power-on, HOT resume (DDR kept) -> "
                    "0x%08x", s->hot_entry);
        a5k_backup_bootmode(A5K_LDR_BOOT_MODE_HOT, "HOT");
        s->off_info_valid = false;          /* micro: off data consumed */
        a5k_gic_restore(s);                 /* after the GIC's own reset */
        /* only acts with -global cxd90014-nand.arm7-stopped-on-hot=on */
        object_property_set_bool(object_resolve_path_type("", "cxd90014-nand",
                                                          NULL),
                                 "hot-power-on", true, &error_abort);
    } else {
        s->gic_kept = false;
        a5k_handoff_restore(s);             /* factory page for this boot */
    }
    if (s->reset_kind == A5K_RESET_POWER) {
        /* power loss: DDR and IRAM content gone, ROM blobs come back next */
        address_space_set(as, A5K_DDR_BASE, 0, A5K_DDR_SIZE,
                          MEMTXATTRS_UNSPECIFIED);
        address_space_set(as, A5K_IRAM_BASE, 0, A5K_IRAM_SIZE,
                          MEMTXATTRS_UNSPECIFIED);
        info_report("sony-a5000: power-on (DDR and IRAM cleared)");
        s->off_info_valid = false;          /* micro: off data consumed */
    }
    s->reset_kind = A5K_RESET_SOC;
    a5k_poff_hold(s);
    a5k_submicro_poff_reset(s);

    address_space_read(as, A5K_LOADER_DESC, MEMTXATTRS_UNSPECIFIED, d,
                       sizeof(d));
    for (int i = 0; i < 8; i++) {
        d[i] = le32_to_cpu(d[i]);
    }
    /*
     * A reset sends the secondaries back to the boot-ROM wait loop
     * (a5k_write_smp_stub); the release mailbox written by the previous
     * kernel's cxd90014_smp_init must not survive it, or they jump into
     * that kernel's (now stale) secondary entry before the new kernel
     * releases them.  On power-on the IRAM is zero, which is the state
     * reproduced here [hypothesis: the real boot ROM/bootloader clears
     * it; the normal boot only worked because stage 2 reloads the same
     * kernel at the same address].
     */
    uint32_t mbox[3] = { 0 };
    address_space_write(as, A5K_SMP_MBOX, MEMTXATTRS_UNSPECIFIED, mbox,
                        sizeof(mbox));

    uint32_t entry = cpu_to_le32(hot ? s->hot_entry : A5K_KERNEL_ADDR);
    address_space_write(as, A5K_STUB_ENTRY_LIT, MEMTXATTRS_UNSPECIFIED,
                        &entry, 4);
    if (hot) {
        /*
         * HOT (and SS, below) both enter a kernel resume vector with the MMU off; the
         * stub still programs the GIC (ITARGETSR, ICFGR); r0..r2 are not used.
         * cxd90014_cpu_resume calls pl310_init and cxd90014_smp_init before
         * it restores the saved sp, so it runs on the bootloader's stack:
         * without one (sp = 0 after the CPU reset) the first push faults
         * (DFAR 0xffffffe4).  hypothesis: IRAM top of the sleep-code area,
         * 0xC0020000 (the sp the IRAM sleep code itself ran on at the off,
         * RE_WARM_RESUME.md 1.2); the a5k_cpu_reset handlers ran before
         * this one, so the value sticks.  For SS the snapshot's own
         * sleep_save_sp (in DDR) is used once cxd90014_cpu_resume restores it.
         */
        s->cpu[0]->env.regs[13] = A5K_HOT_SP;
        goto out;
    }

    ext = d[0] == A5K_DESC_MAGIC && d[5] == A5K_DESC_XMAGIC &&
          a5k_ddr_range(d[6], d[2]) && a5k_ddr_range(d[7], d[4]) &&
          (d[6] >= d[7] + d[4] || d[7] >= d[6] + d[2]);
    if (d[0] == A5K_DESC_MAGIC && d[2] &&
        (ext || (d[2] <= A5K_INITRD_ADDR - A5K_KERNEL_ADDR &&
                 d[4] <= 8 * MiB))) {
        if (s->ss_after_stage1 && !ext) {
            uint32_t zero[6] = { 0 };

            s->ss_after_stage1 = false;
            address_space_write(as, A5K_LOADER_DESC, MEMTXATTRS_UNSPECIFIED,
                                zero, sizeof(zero));
            address_space_set(as, A5K_IRAM_BASE, 0, A5K_IRAM_SIZE,
                              MEMTXATTRS_UNSPECIFIED);
            a5k_ssboot_load(s);
            a5k_backup_bootmode(A5K_LDR_BOOT_MODE_SS, "SS");
            info_report("sony-a5000: power-on, SS WBI-snapshot boot after "
                        "the NAND work -> 0x%08x", A5K_SSBOOT_RESUME);
            entry = cpu_to_le32(A5K_SSBOOT_RESUME);
            address_space_write(as, A5K_STUB_ENTRY_LIT,
                                MEMTXATTRS_UNSPECIFIED, &entry, 4);
            s->cpu[0]->env.regs[13] = A5K_HOT_SP;
            goto out;
        }
        /* stage 2: kernel + initrd read from NAND by stage 1 */
        uint32_t kdst = ext ? d[6] : A5K_KERNEL_ADDR;
        uint32_t idst = ext ? d[7] : A5K_INITRD_ADDR;
        g_autofree uint8_t *k = g_malloc(d[2]);
        g_autofree uint8_t *r = g_malloc(MAX(d[4], 1));
        address_space_read(as, d[1], MEMTXATTRS_UNSPECIFIED, k, d[2]);
        address_space_read(as, d[3], MEMTXATTRS_UNSPECIFIED, r, d[4]);
        address_space_write(as, kdst, MEMTXATTRS_UNSPECIFIED, k, d[2]);
        address_space_write(as, idst, MEMTXATTRS_UNSPECIFIED, r, d[4]);
        uint32_t zero[6] = { 0 };
        address_space_write(as, A5K_LOADER_DESC, MEMTXATTRS_UNSPECIFIED,
                            zero, sizeof(zero));
        if (ext) {
            /* enter the image at its load address (boot stub literal) */
            entry = cpu_to_le32(kdst);
            address_space_write(as, A5K_STUB_ENTRY_LIT,
                                MEMTXATTRS_UNSPECIFIED, &entry, 4);
            info_report("sony-a5000: stage 2 — kernel %u B @0x%08x, "
                        "initrd %u B @0x%08x from NAND", d[2], kdst, d[4],
                        idst);
            /* this kernel carries its own built-in command line and has
             * no kemco parser: no kemco block */
            goto out;
        }
        info_report("sony-a5000: stage 2 — kernel %u B, initrd %u B from NAND",
                    d[2], d[4]);
        a5k_wbimem_preload(s);
    } else {
        address_space_write(as, A5K_KERNEL_ADDR, MEMTXATTRS_UNSPECIFIED,
                            s->kernel, s->kernel_len);
        if (s->initrd_len) {
            address_space_write(as, A5K_INITRD_ADDR, MEMTXATTRS_UNSPECIFIED,
                                s->initrd, s->initrd_len);
            /*
             * The cmdline declares an 8 MiB initrd window and the kernel
             * unpacks all of it; after a warm reset the rest still held
             * the previous kernel's data ("junk in compressed archive",
             * then a panic in mount_block_root).  The real bootloader's
             * ext2 initrd ignores trailing bytes; ours is a cpio, so clear
             * the remainder of the window (docs/RE/emulator/RE_REBOOT.md).
             */
            if (s->initrd_len < 8 * MiB) {
                address_space_set(as, A5K_INITRD_ADDR + s->initrd_len, 0,
                                  8 * MiB - s->initrd_len,
                                  MEMTXATTRS_UNSPECIFIED);
            }
        }
        if (s->loader) {
            info_report("sony-a5000: stage 1 (loader)");
        }
    }
    a5k_write_kemco(s->cmdline);
out:
    s->lens_pwr_req = false;
    s->rtc_ack = 0;
    if (s->submicro_t && s->submicro) {
        s->submicro_step = 0;
        s->submicro_run = false;
        s->submicro_wait_cpu = hot;
        if (hot) {
            /*
             * HOT power-on: the kernel is back within ~0.1 s.  The micro
             * does not strobe until the CPU has clocked its first slot-A
             * frame (a5k_submicro_xfer): a p0.12 edge 50 ms after the wake
             * reached av-cam's link before it was set up again and its
             * assert (439B193C) oopsed task 99 [H: the real micro's start
             * condition is not known; "first CPU frame = link up" is the
             * event that fits].  The old fixed 8 s start held the lens
             * power request (slot-B TLV 0x0A) back for 7 s after every
             * wake (RE_EMULATOR_FIDELITY.md section 19).
             */
            timer_del(s->submicro_t);
        } else {
            /* cold / SS power-on: start once the kernel is up (bring-up
             * value, unchanged) */
            timer_mod(s->submicro_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      8 * NANOSECONDS_PER_SECOND);
        }
    }
}

static void a5k_init_done(Notifier *n, void *data)
{
    A5KMachineState *s = container_of(n, A5KMachineState, init_done);
    qemu_register_reset(a5k_boot_reset, s);   /* before rom_reset */
}

/* ---- machine ---- */

/*
 * Kernel console selection (docs/RE/emulator/RE_GUEST_SHELL.md sections 2, 4, 6.1).
 * Only the console=ttynull token of the stock cmdline is replaced:
 * - ttynull: stock, the cmdline stays exactly a5k_default_cmdline.
 * - ttyAM1 (UART2, 0xF2002000, GIC 152): nobody else uses this port
 *   (/proc/interrupts 152 = cxd90014-uart, 150 = liro-150).  Stock init
 *   reopens fds 0-2 on /dev/console and runs its own root shell there
 *   (/sbin/init shell_loop_pvt@0x96a4); the UI comes up normally.
 * - ttyAM0 (UART0): init parse_cmdline@0x934c matches console=ttyAM0 and
 *   opens /dev/ttycons, so Linux takes IRQ 150 before av-cam; av-cam's
 *   monitor def_inh(150) then returns -33 and the system ends in the
 *   exception monitor at ~70 s.  Early-boot logs only, no UI.
 * Returns the replacement text, or NULL for the stock token.
 */
static const char *a5k_console_token(A5KMachineState *s)
{
    const char *con = s->console;

    if (!con) {
        if (s->shell_socket) {
            con = "ttyAM1";
        } else if (s->debug_console) {
            con = "ttyAM1";
        } else {
            con = "ttynull";
        }
    }
    if (s->shell_socket && strcmp(con, "ttyAM1") != 0) {
        error_report("sony-a5000: shell-socket needs console=ttyAM1 "
                     "(got console=%s)", con);
        exit(1);
    }
    if (!strcmp(con, "ttynull")) {
        return NULL;
    }
    if (!strcmp(con, "ttyAM1")) {
        /*
         * loglevel=4: Sony's pl011_int prints "amba2:%d:TXRIS" under the
         * port lock; on this RT kernel that printk flushes queued messages
         * to the same console and re-takes the lock (BUG in
         * rt_spin_lock_slowlock) when warnings are queued, as after a HOT
         * resume.  Levels 0-3 still reach the shell console
         * (docs/RE/emulator/RE_UART_RESUME.md).  Debug console only.
         */
        return "console=ttyAM1 amba2.console=1 loglevel=4";
    }
    warn_report("sony-a5000: console=ttyAM0 conflicts with av-cam's "
                "monitor on UART0; the stock UI will not start "
                "(docs/RE/emulator/RE_GUEST_SHELL.md section 2)");
    return "console=ttyAM0 amba2.console=1";
}

/*
 * Wi-Fi (docs/RE/emulator/RE_WIFI.md section 7.1): mmc1 = F_SDH30 #1 (SDHCI v3,
 * vendor window 0x100+ in the io-f0 register file like mmc0) at 0xF0301000,
 * GIC 221 (RE_STORAGE_USB section 3; mmcioWrapper channel = Backup
 * 0x013E000C & 0xF = 1), with the soldered AR6003 SDIO module on its bus.
 * Module power: p1.4 = CHIP_PWD_L, p6.2/p6.3 = supplies [?]
 * (libWlanResource setPortToStartWlan_Stamina, RE_WIFI section 1.3).
 */
static void a5k_wifi_init(A5KMachineState *s, qemu_irq *pic)
{
    DeviceState *h = qdev_new("generic-sdhci");

    qdev_prop_set_uint8(h, "sd-spec-version", 3);
    qdev_prop_set_uint8(h, "uhs", 0);
    qdev_prop_set_uint64(h, "capareg", 0x017834b4);   /* as mmc0 */
    sysbus_realize_and_unref(SYS_BUS_DEVICE(h), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(h), 0, 0xF0301000);
    sysbus_connect_irq(SYS_BUS_DEVICE(h), 0, pic[GIC_ID(221)]);
    if (s->wifi_off) {
        return;
    }
    DeviceState *card = qdev_new("ar6003-sdio");
    object_property_add_child(OBJECT(s), "ar6003", OBJECT(card));
    qemu_configure_nic_device(card, false, NULL);
    qdev_realize_and_unref(card, qdev_get_child_bus(h, "sd-bus"),
                           &error_fatal);
    qdev_connect_gpio_out_named(s->gpio, "out", 1 * 32 + 4,
                                qdev_get_gpio_in_named(card, "pwd", 0));
    qdev_connect_gpio_out_named(s->gpio, "out", 6 * 32 + 2,
                                qdev_get_gpio_in_named(card, "vdd", 0));
    qdev_connect_gpio_out_named(s->gpio, "out", 6 * 32 + 3,
                                qdev_get_gpio_in_named(card, "vdd", 1));
}

/* The two levels straddle the native ADC hysteresis band. */
static void a5k_apply_orientation_inputs(A5KMachineState *s)
{
    for (int i = 0; i < 2; i++) {
        cxd90014_adc_set_idle(s->adc[0], 6 + i,
                             s->orientation_inputs & (1 << i) ? 1023 : 384);
    }
}

static void a5k_init(MachineState *ms)
{
    A5KMachineState *s = A5K_MACHINE(ms);
    MemoryRegion *sysmem = get_system_memory();
    unsigned int ncpu = ms->smp.cpus;
    DeviceState *mp, *dev;
    DeviceState *still_aif = NULL, *ccnr_still = NULL;
    DeviceState *sweep_aif = NULL;
    qemu_irq pic[A5K_NUM_IRQ - 32];

    if (ms->ram_size != A5K_DDR_SIZE) {
        error_report("sony-a5000: RAM is fixed at 512M");
        exit(1);
    }
    memory_region_add_subregion(sysmem, A5K_DDR_BASE, ms->ram);

    /* 16 MiB on-chip memory at PA 0xC0000000 (kernel map_io maps it at
     * VA 0xC0000000 cached and 0xC1000000 uncached).  0xC0005000 is the
     * secondary-CPU release mailbox written by cxd90014_smp_init. */
    memory_region_init_ram(&s->iram, NULL, "a5k.iram", 16 * MiB, &error_fatal);
    memory_region_add_subregion(sysmem, 0xC0000000, &s->iram);

    for (unsigned i = 0; i < ncpu; i++) {
        Object *o = object_new(ms->cpu_type);
        object_property_set_int(o, "reset-cbar", A5K_PERIPH_BASE,
                                &error_abort);
        /* cxd90014_cpu_resume runs two instructions after its MMU enable
         * from an XN identity section (docs/RE/emulator/RE_WARM_RESUME.md 3.3) */
        object_property_set_bool(o, "sctlr-fetch-delay", true,
                                 &error_abort);
        /* The kernel enters in SVC mode from a non-secure-agnostic
         * bootloader; keep EL3 so secure CP15 accesses behave. */
        qdev_realize(DEVICE(o), NULL, &error_fatal);
        s->cpu[i] = ARM_CPU(o);
        qemu_register_reset(a5k_cpu_reset, s->cpu[i]);
    }

    /* ARM7 sub-CPU SRAM (UDIF "arm7_sram", 16 KiB at PA 0).  The Sony
     * bootloader leaves the NAND geometry at +0x3F00 for lld.ko
     * (boss_lld_direct_get_dev_info_save_sram).  The 13 words below are the
     * real camera's copy, recovered from lld's .bss (VA 0x3f018b78) in the
     * WBI RAM snapshot via its page tables. */
    memory_region_init_ram(&s->arm7_sram, NULL, "a5k.arm7-sram", 16 * KiB,
                           &error_fatal);
    memory_region_add_subregion(sysmem, 0x00000000, &s->arm7_sram);
    {
        static const uint32_t nand_devinfo[13] = {
            0x00000000, 0xc0000c00, 0x00000006, 0x00000001, 0x00000800,
            0x0000002e, 0x00000005, 0x0000c350, 0, 0, 0, 0, 0x00000004,
        };
        uint32_t le[13];
        for (int i = 0; i < 13; i++) {
            le[i] = cpu_to_le32(nand_devinfo[i]);
        }
        rom_add_blob_fixed("a5k.nand-devinfo", le, sizeof(le), 0x3F00);

        /* ARM7 NAND firmware already running (SRAM+0x3F40 firm_status = 2):
         * on a cold boot lld.ko never (re)starts the ARM7. */
        uint32_t two = cpu_to_le32(2);
        rom_add_blob_fixed("a5k.arm7-status", &two, 4, 0x3F40);

        /* On-chip RAM left by the bootloader: initial bad-block list and
         * init_param + init_reg_param for nand.ko boot_mode=1/resume.
         * Both read from the real camera (/dev/mem, PA 0xC0000C00 /
         * 0xC0001500, re/device/hwdump/IRAM.BIN): u16 list {0x10 (factory
         * bad block of this unit), 0..5 (boot area)}, init_param[2] = 7. */
        static const uint16_t ibt[16] = {
            0x0010, 0, 1, 2, 3, 4, 5, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
            0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
        };
        rom_add_blob_fixed("a5k.nand-ibt", ibt, sizeof(ibt), 0xC0000C00);
        static const uint32_t ip[5 + 50] = {
            0x00000000, 0xC0000C00, 0x00000007, 0x00000004, 0xC0001514,
            0x00000000, 0x000001f4, 0x000001f4, 0x000001f4, 0x000001f4,
            0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
            0x00000000, 0x00000001, 0x00000001, 0x00000001, 0x00001f1f,
            0x00000b4d, 0x0000001a, 0x0000000c, 0x00000000, 0x00000040,
            0x00000001, 0x00001000, 0x00000100, 0x00000000, 0x00000000,
            0x00420010, 0x00000000, 0x00000000, 0x00000000, 0x00000008,
            0x00000003, 0x00000001, 0x0001a000, 0x00000000, 0x0000ffff,
            0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x0000001a,
            0x001f013b, 0x0000ffff, 0x000000ec, 0x00000000, 0x00000010,
            0x00000001, 0x00000800, 0x0000002e, 0x00000005, 0x0000c350,
        };
        rom_add_blob_fixed("a5k.nand-initparam", ip, sizeof(ip), 0xC0001500);
    }

    /* Cortex-A5 MPCore private peripherals: same map as A9 MPCore. */
    mp = qdev_new(TYPE_A9MPCORE_PRIV);
    qdev_prop_set_uint32(mp, "num-cpu", ncpu);
    qdev_prop_set_uint32(mp, "num-irq", A5K_NUM_IRQ);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(mp), &error_fatal);
    s->gic = &A9MPCORE_PRIV(mp)->gic;
    sysbus_mmio_map(SYS_BUS_DEVICE(mp), 0, A5K_PERIPH_BASE);
    for (unsigned i = 0; i < ncpu; i++) {
        DeviceState *cd = DEVICE(s->cpu[i]);
        sysbus_connect_irq(SYS_BUS_DEVICE(mp), i,
                           qdev_get_gpio_in(cd, ARM_CPU_IRQ));
        sysbus_connect_irq(SYS_BUS_DEVICE(mp), i + ncpu,
                           qdev_get_gpio_in(cd, ARM_CPU_FIQ));
    }
    for (int i = 0; i < A5K_NUM_IRQ - 32; i++) {
        pic[i] = qdev_get_gpio_in(mp, i);
    }

    sysbus_create_varargs("l2x0", A5K_L2C_BASE, NULL);

    /* UART0..2 = -serial #1..#3.  UART2 can also be a TCP server
     * (shell-socket=HOST:PORT) for the init shell on ttyAM1. */
    for (int i = 0; i < 3; i++) {
        Chardev *chr = serial_hd(i);
        if (i == 2 && s->shell_socket) {
            if (chr) {
                error_report("sony-a5000: shell-socket and a third -serial "
                             "both claim UART2");
                exit(1);
            }
            g_autofree char *spec = g_strdup_printf(
                "tcp:%s,server=on,wait=off", s->shell_socket);
            chr = qemu_chr_new("a5k-shell", spec, NULL);
            if (!chr) {
                error_report("shell-socket=%s: cannot create the chardev",
                             s->shell_socket);
                exit(1);
            }
        }
        if (i == 1 && s->lens && strcmp(s->lens, "none")) {
            /*
             * UART1 = the lens line (docs/RE/emulator/RE_LENS_EMOUNT.md 9.3).
             * The lens model writes the reply bytes the RX DMA leaves in the
             * FIFO into this chardev; av-cam takes them in its UART1 receive
             * timeout interrupt (liro-151 -> 43993840).  UARTCLK 48 MHz
             * [inferred: IBRD 4 / FBRD 0 is av-cam's 750 000 baud setting].
             */
            Clock *uclk = clock_new(OBJECT(ms), "uart1-clk");
            DeviceState *u = qdev_new(TYPE_PL011);

            clock_set_hz(uclk, 48000000);
            if (!chr) {
                chr = qemu_chr_new("a5k-lens-line", "null", NULL);
            }
            s->lens_uart = chr;
            qdev_prop_set_chr(u, "chardev", chr);
            qdev_prop_set_bit(u, "rx-timeout", true);
            qdev_connect_clock_in(u, "clk", uclk);
            sysbus_realize_and_unref(SYS_BUS_DEVICE(u), &error_fatal);
            sysbus_mmio_map(SYS_BUS_DEVICE(u), 0, A5K_UART_BASE + i * 0x1000);
            sysbus_connect_irq(SYS_BUS_DEVICE(u), 0, pic[GIC_ID(150 + i)]);
            continue;
        }
        pl011_create(A5K_UART_BASE + i * 0x1000, pic[GIC_ID(150 + i)], chr);
    }

    dev = qdev_new("cxd4115-timer");
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, A5K_TIMER_BASE);
    for (int i = 0; i < 16; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), i, pic[GIC_ID(153 + i)]);
    }

    /* Watchdog: a CXD4115 timer channel whose CTRL bit31 resets the SoC. */
    dev = qdev_new("cxd4115-timer");
    s->wdt = dev;
    qdev_prop_set_uint32(dev, "num-channels", 1);
    qdev_prop_set_bit(dev, "watchdog", true);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF2402000);

    /* SD slot: Fujitsu F_SDH30 = SDHCI v3 (vendor regs 0x100+ fall into the
     * register file), mmc0 @0xF0300000 GIC 218.  -drive if=sd,file=... */
    DriveInfo *sd = drive_get(IF_SD, 0, 0);
    {
        DeviceState *h = qdev_new("generic-sdhci");
        qdev_prop_set_uint8(h, "sd-spec-version", 3);
        qdev_prop_set_uint8(h, "uhs", 0);
        qdev_prop_set_uint64(h, "capareg", 0x017834b4);  /* 3.3V, HS, ADMA2, SDMA */
        qdev_prop_set_uint32(h, "write-busy-us", s->sd_write_us);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(h), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(h), 0, 0xF0300000);
        sysbus_connect_irq(SYS_BUS_DEVICE(h), 0, pic[GIC_ID(218)]);
        if (sd) {
            DeviceState *card = qdev_new("sd-card");
            qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(sd),
                                    &error_fatal);
            qdev_realize_and_unref(card, qdev_get_child_bus(h, "sd-bus"),
                                   &error_fatal);
        }
    }

    dev = qdev_new("cxd90014-sysctl");
    s->sysctl = dev;
    s->sd_card = sd != NULL && !s->sd_card_boot_off;
    qdev_prop_set_bit(dev, "sd-present", s->sd_card);
    object_property_set_bool(OBJECT(dev), "sd-write-protect",
                             s->sd_write_protect, &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF2915000);

    /* GPIO ports p0..p17; pin IRQs p0.0-15 -> 121+, p0.16 -> 144,
     * p1.0-6 -> 137+ */
    dev = qdev_new("cxd90014-gpio");
    if (!s->lens || !strcmp(s->lens, "none")) {
        s->lens_ekit = false;
    } else if (!strcmp(s->lens, "ekit")) {
        s->lens_ekit = true;
    } else {
        error_report("sony-a5000: lens=%s: expected none or ekit", s->lens);
        exit(1);
    }
    qdev_prop_set_bit(dev, "lens-attached", s->lens_ekit);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, A5K_GPIO_BASE);
    for (int pn = 0; pn <= 16; pn++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), pn,
                           pic[GIC_ID(pn < 16 ? 121 + pn : 144)]);
    }
    for (int pn = 0; pn <= 6; pn++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 17 + pn, pic[GIC_ID(137 + pn)]);
    }
    s->gpio = dev;
    s->submicro_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, a5k_submicro_tick, s);
    /* power-off line p0.10 -> sub-micro (power cycle / power off) */
    if (!s->poff || !strcmp(s->poff, "auto")) {
        s->poff_mode = A5K_POFF_AUTO;
    } else if (!strcmp(s->poff, "restart")) {
        s->poff_mode = A5K_POFF_RESTART;
    } else if (!strcmp(s->poff, "off")) {
        s->poff_mode = A5K_POFF_OFF;
    } else {
        error_report("sony-a5000: poff=%s: expected auto, restart or off",
                     s->poff);
        exit(1);
    }
    /* camera off = suspended VM; power-on through the wakeup path */
    qemu_register_wakeup_support();
    s->wakeup.notify = a5k_power_wakeup;
    qemu_register_wakeup_notifier(&s->wakeup);
    s->suspend.notify = a5k_power_suspended;
    qemu_register_suspend_notifier(&s->suspend);
    s->poff_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, a5k_poff_cycle, s);
    qdev_connect_gpio_out_named(dev, "out", 0 * 32 + A5K_POFF_PIN,
                                qemu_allocate_irq(a5k_poff_line, s, 0));

    /* ADC units 0/1 (resistor-ladder keys, zoom lever), GIC 215/216 */
    for (int u = 0; u < 2; u++) {
        s->adc[u] = sysbus_create_simple("cxd90014-adc",
                                         0xF2406000 + u * 0x1000,
                                         pic[GIC_ID(215 + u)]);
    }
    /*
     * Orientation sensor = ADC unit 0 ch 6 and 7 (av-cam 43989958 reads
     * (unit, ch) from 0x43E1F530/38 and 0x43E1F52C/40 = (0, 6), (0, 7)
     * [V: run]).  Each channel sets one state bit with hysteresis: it stays
     * set while the level is above the band 465..528 (0x43E57954/56) and is
     * cleared below it.  The two bits index {0, 1, 3, 2} (0x43E7521D) ->
     * quadrant (0x43E75216) -> Exif orientation {1, 6, 3, 8} (0x43C0345F)
     * [V: run, both bits set with 1023 -> quadrant 2 -> Exif 3].  Both
     * channels below the band = quadrant 0 = level camera, Exif 1.  The level
     * 384 is [H] (the real sensor's output for a level camera is not known).
     */
    a5k_apply_orientation_inputs(s);

    /* control-wheel TPU counter (docs/RE/emulator/RE_WHEEL_ZOOM_DATE.md 1) */
    s->jog = qdev_new(TYPE_CXD90014_JOG);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(s->jog), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(s->jog), 0, 0xF2404000, 0);

    /* camera buttons from the host keyboard (after GPIO and ADC exist) */
    qemu_input_handler_activate(
        qemu_input_handler_register(NULL, &a5k_key_handler));

    /* SIO ch0..4, GIC 201..205; sub-micro link on ch0 (frames) / ch3 */
    dev = qdev_new("cxd90014-sio");
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    if (s->submicro) {
        gsize flen;
        const char *fn = s->submicro_file ? s->submicro_file :
                         "emulator/data/submicro_frames.bin";
        if (!g_file_get_contents(fn, (gchar **)&s->submicro_frames, &flen,
                                 NULL) || flen < 256) {
            error_report("sony-a5000: submicro frames %s missing", fn);
            exit(1);
        }
        if (s->sd_card) {
            a5k_submicro_card_inserted(s->submicro_frames);
        }
        /* the power lever starts ON (snapshot byte 28 bit 0 = 1) */
        s->lever_on = true;
        a5k_submicro_front_key(s, A5K_LEVER_BIT, true);
        cxd90014_sio_attach(dev, 0, a5k_submicro_xfer, s);
        cxd90014_sio_attach(dev, 3, a5k_submicro_xfer, s);
        s->ca_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, a5k_ca_cb, s);
        s->ca_exp_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, a5k_ca_exp_cb, s);
        qdev_connect_gpio_out_named(s->gpio, "out", 7 * 32 + 15,
                                    qemu_allocate_irq(a5k_ca_line, s, 15));
        qdev_connect_gpio_out_named(s->gpio, "out", 7 * 32 + 13,
                                    qemu_allocate_irq(a5k_ca_line, s, 13));
        qdev_connect_gpio_out_named(s->gpio, "out", 10 * 32 + 3,
                                    qemu_allocate_irq(a5k_ca_s2req, s, 0));
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF2405000);
    for (int c = 0; c < 5; c++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), c, pic[GIC_ID(201 + c)]);
    }

    /* NFC dynamic tag: SIO2, SW P7.10, SEL P7.14, RFDET P0.8, data-ready
     * IRQ GIC 125 (docs/RE/emulator/RE_NFC.md section 4); nfc=ID = virtual phone */
    {
        Chardev *nfc_chr = NULL;
        if (s->nfc) {
            nfc_chr = qemu_chr_find(s->nfc);
            if (!nfc_chr) {
                error_report("sony-a5000: nfc=%s: no such -chardev", s->nfc);
                exit(1);
            }
        }
        a5k_nfc_create(dev, s->gpio, pic[GIC_ID(125)], nfc_chr);
    }

    /* VPH display controller + SYSV frame timer: panel = console 0, HDMI
     * line output = console 1 (HMP: screendump FILE vph 1) */
    dev = qdev_new("cxd90014-vph");
    qdev_set_id(dev, g_strdup("vph"), &error_fatal);
    qdev_prop_set_bit(dev, "yc-codec", s->yc_codec);
    if (s->movie_play) {
        qdev_prop_set_bit(dev, "syshs-frame-pulse", true);
        qdev_prop_set_bit(dev, "field-bit", true);
    }
    qdev_prop_set_bit(dev, "v60", s->v60);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3440000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, 0xF3402000);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(98)]);
    qdev_connect_gpio_out_named(dev, "sysv-hs", 0, pic[GIC_ID(99)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1, pic[GIC_ID(101)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 2, pic[GIC_ID(102)]);

    /* timing-event selector 0xF3C30000, IRQ 83 (8 ch) / 84 (10 src) */
    DeviceState *vph = dev;
    dev = qdev_new("cxd90014-evsel");
    /* engine frame event (source 29) is driven by the SYSV V clock */
    qdev_prop_set_bit(dev, "ext-vd", true);
    qdev_prop_set_bit(dev, "two-mhz", s->v60);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    qdev_connect_gpio_out(vph, 0, qdev_get_gpio_in(dev, 0));
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3C30000);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(83)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1, pic[GIC_ID(84)]);

    /* ---- camera front end (docs/RE/emulator/RE_SENSOR_ISP.md §4.a) ---- */
    {
        /* P2S sensor register writer, IRQ 38 */
        dev = qdev_new("cxd90014-p2s");
        DeviceState *sensor = dev;
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3C00000);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(38)]);

        /* SIF sync-code counters, clocked by the input unit's frames */
        DeviceState *sif = qdev_new("cxd90014-sif");
        sysbus_realize_and_unref(SYS_BUS_DEVICE(sif), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(sif), 0, 0xF3122000);

        /* AIF channel groups of the camera pipeline: table 0x43B278D4
         * {base, channels}; the CamCore unit groups follow their unit's
         * frame end, the others complete after a delay.  irq1/irq3 = GIC
         * line of channel 1 / 3 (0 = none): ISRs 438CB804.. watch these
         * channels' status nibbles (RC objects, docs/RE/emulator/RE_SENSOR_ISP.md §7.1) */
        static const struct {
            hwaddr base;
            int nch, irq1, irq3, group_irq;
        } aifg[] = {
            { 0xF3002000, 6 }, { 0xF3102000, 6 }, { 0xF3131000, 1 },
            { 0xF3020000, 4 }, { 0xF3041000, 2 },
            { 0xF3881000, 4, 40, 41 }, { 0xF3891000, 4, 42, 43 },
            { 0xF3981000, 4, 44, 45 }, { 0xF30A1000, 2, 46 },
            { 0xF30B1000, 2, 47 }, { 0xF31A1000, 2, 48 },
            { 0xF31B1000, 2, 49 }, { 0xF31C1000, 2, 50 },
            { 0xF3811000, 3 }, { 0xF3911000, 3 },
            { .base = 0xF3800000, .nch = 5, .group_irq = 77 },
            { .base = 0xF3900000, .nch = 5, .group_irq = 78 },
            { 0xF31D0000, 3 },
        };
        DeviceState *aif[ARRAY_SIZE(aifg)];
        DeviceState *ccnr_spica = NULL, *ccnr_rc = NULL, *ccnr_thumb = NULL;
        DeviceState *ccnr_thumb_alt = NULL;

        if (s->ccnr_gray) {
            for (int i = 0; i < ARRAY_SIZE(aifg); i++) {
                aif[i] = qdev_new("cxd90014-aif");
                switch (aifg[i].base) {
                case 0xF3811000:
                    ccnr_spica = ccnr_still = aif[i];
                    break;
                case 0xF3891000:
                    ccnr_rc = aif[i];
                    break;
                case 0xF30A1000:
                    ccnr_thumb = aif[i];
                    break;
                case 0xF30B1000:
                    ccnr_thumb_alt = aif[i];
                    break;
                }
            }
        }

        for (int i = 0; i < ARRAY_SIZE(aifg); i++) {
            hwaddr base = aifg[i].base;
            /* S28 framing can schedule a working-frame resize on F31A. */
            bool resize = base == 0xF30A1000 || base == 0xF30B1000 ||
                          (s->ccnr_gray && base == 0xF31A1000);

            if (!s->ccnr_gray) {
                aif[i] = qdev_new("cxd90014-aif");
            }
            qdev_prop_set_uint64(aif[i], "base", base);
            qdev_prop_set_uint32(aif[i], "nch", aifg[i].nch);
            qdev_prop_set_bit(aif[i], "frame-sync", i < 2);
            qdev_prop_set_bit(aif[i], "yc-codec", s->yc_codec);
            if (s->movie_play) {
                qdev_prop_set_bit(aif[i], "movie-layer", true);
            }
            if (base == 0xF3881000) {
                /* RC output ch26 = nibble 3 writes the ch51 live-view
                 * buffer; debug lv-source frames go there only
                 * (docs/RE/emulator/RE_LIVEVIEW_IMAGE.md §2.1, §4) */
                qdev_prop_set_int32(aif[i], "lv-ch", 3);
                sweep_aif = aif[i];
                cxd_vph_set_review_aif(vph, sweep_aif);
            }
            if (resize) {
                /* Both playback resize/rotate instances (RE_SA_JPEG.md). */
                qdev_prop_set_uint64(aif[i], "rot-unit", base - 0x1000);
            }
            if (s->ccnr_gray) {
                if (aif[i] == ccnr_rc) {
                    qdev_prop_set_bit(aif[i], "ccnr-rc-crop", true);
                    qdev_prop_set_bit(aif[i], "ccnr-atlas-gray", true);
                    /* CamCore unit 1 group, realized earlier in this loop */
                    assert(aifg[1].base == 0xF3102000);
                    object_property_set_link(OBJECT(aif[i]), "ccnr-camcore",
                                             OBJECT(aif[1]), &error_fatal);
                }
                if (base == 0xF3800000 || aif[i] == ccnr_thumb ||
                    aif[i] == ccnr_thumb_alt) {
                    qdev_prop_set_bit(aif[i], "ccnr-iib-identity", true);
                }
                if (base == 0xF3800000) {
                    /*
                     * Only for a group after the SPICA one: a link to a
                     * device that is not realized yet is stored as NULL.
                     */
                    object_property_set_link(OBJECT(aif[i]), "ccnr-receiver",
                                             OBJECT(ccnr_spica), &error_fatal);
                }
                if (aif[i] == ccnr_spica) {
                    qdev_prop_set_bit(aif[i], "ccnr-iib-identity", true);
                    object_property_set_link(OBJECT(aif[i]), "ccnr-thumb",
                                             OBJECT(ccnr_thumb), &error_fatal);
                    object_property_set_link(OBJECT(aif[i]), "ccnr-thumb-alt",
                                             OBJECT(ccnr_thumb_alt),
                                             &error_fatal);
                    object_property_set_link(OBJECT(aif[i]), "ccnr-crop",
                                             OBJECT(ccnr_rc), &error_fatal);
                }
            }
            if (base == 0xF3002000) {
                still_aif = s->still_aif = aif[i];
                qdev_prop_set_uint16(still_aif, "raw-exposure-reference",
                                     s->raw_exposure_reference);
            }
            if (s->movie_scene && (base == 0xF3811000 ||
                                   base == 0xF3800000 || base == 0xF3900000)) {
                cxd_aif_set_movie_panel(aif[i], vph);
            }
            if (s->movie_scene && base == 0xF3811000) {
                object_property_set_link(OBJECT(aif[i]), "movie-rc",
                                         OBJECT(sweep_aif), &error_fatal);
            }
            sysbus_realize_and_unref(SYS_BUS_DEVICE(aif[i]), &error_fatal);
            sysbus_mmio_map(SYS_BUS_DEVICE(aif[i]), 0, base);
            if (base == 0xF3811000 && (s->ccnr_gray || s->movie_scene)) {
                sysbus_mmio_map(SYS_BUS_DEVICE(aif[i]), 1, 0xF3850500);
                sysbus_mmio_map(SYS_BUS_DEVICE(aif[i]), 2, 0xF3850610);
                sysbus_connect_irq(SYS_BUS_DEVICE(aif[i]), 8, pic[GIC_ID(74)]);
            }
            if (aifg[i].group_irq) {
                /* Each VFX ISR handles the enabled channels of one group. */
                DeviceState *orgate = qdev_new(TYPE_OR_IRQ);

                qdev_prop_set_uint16(orgate, "num-lines", aifg[i].nch);
                qdev_realize_and_unref(orgate, NULL, &error_fatal);
                qdev_connect_gpio_out(orgate, 0,
                                      pic[GIC_ID(aifg[i].group_irq)]);
                for (int ch = 0; ch < aifg[i].nch; ch++) {
                    sysbus_connect_irq(SYS_BUS_DEVICE(aif[i]), ch,
                                       qdev_get_gpio_in(orgate, ch));
                }
            }
            if (resize || base == 0xF3881000) {
                /* Strip loader at unit +0x9000 (RE_SA_JPEG.md 7.3). */
                sysbus_mmio_map(SYS_BUS_DEVICE(aif[i]), 1, base + 0x8000);
            }
            if (base == 0xF3881000) {
                /* RC memory strip bank (Clear Image Zoom live view,
                 * docs/RE/display/0016 s22); was on io-f0 before. */
                sysbus_mmio_map(SYS_BUS_DEVICE(aif[i]), 2, 0xF388B000);
            }
            if (aifg[i].irq1) {
                sysbus_connect_irq(SYS_BUS_DEVICE(aif[i]), 1,
                                   pic[GIC_ID(aifg[i].irq1)]);
            }
            if (aifg[i].irq3) {
                sysbus_connect_irq(SYS_BUS_DEVICE(aif[i]), 3,
                                   pic[GIC_ID(aifg[i].irq3)]);
            }
        }

        /* IDT develop/FOPD control 0xF3020400 (IRQ 72), its frame ends on
         * the completion of AIF group 0xF3020000 = aif[3]; OPD units
         * 0xF3030000 (IRQs 67-70).  docs/RE/emulator/RE_RAW_DEVELOP.md §7.2-§7.3 */
        dev = qdev_new("cxd90014-idt");
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3020400);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(72)]);
        qdev_connect_gpio_out_named(aif[3], "done", 0,
                                    qdev_get_gpio_in(dev, 0));
        /* SPICA units 0xF3810000 (IRQ 81) / 0xF3910000 (IRQ 82): a job ends
         * at the completion of the unit's AIF group 0xF3811000 = aif[13] /
         * 0xF3911000 = aif[14].  docs/RE/emulator/RE_SA_JPEG.md §5 [H] */
        for (int k = 0; k < 2; k++) {
            dev = qdev_new("cxd90014-spica");
            qdev_prop_set_uint64(dev, "base", 0xF3810000 + k * 0x100000);
            sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
            sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3810000 + k * 0x100000);
            sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(81 + k)]);
            assert(aifg[13 + k].base == 0xF3811000 + k * 0x100000);
            qdev_connect_gpio_out_named(aif[13 + k], "done", 0,
                                        qdev_get_gpio_in(dev, 0));
            qdev_connect_gpio_out_named(aif[13 + k], "spica-pair-done", 0,
                                        qdev_get_gpio_in(dev, 1));
        }
        /* live-view pyramid for face detection, IRQ 73 (its AIF group
         * 0xF3041000 is above); RE_EMULATOR_FIDELITY.md section 19 */
        dev = qdev_new("cxd90014-pyr");
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3040000);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(73)]);

        dev = s->opd_dev = qdev_new("cxd90014-opd");
        object_property_set_link(OBJECT(dev), "scene-aif", OBJECT(sweep_aif),
                                 &error_fatal);
        object_property_set_link(OBJECT(dev), "sensor", OBJECT(sensor),
                                 &error_fatal);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3030000);
        for (int k = 0; k < 4; k++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(dev), k, pic[GIC_ID(67 + k)]);
        }

        /* CamCore "Pig" frame/IRQ blocks: unit 0 (IRQ 36), unit 1 (37),
         * input unit 0xF3120000 (35) */
        static const struct { hwaddr base; int irq; } pig[] = {
            { 0xF3000000, 36 }, { 0xF3100000, 37 }, { 0xF3120000, 35 },
        };
        DeviceState *pig_unit[2] = { NULL };
        for (int i = 0; i < ARRAY_SIZE(pig); i++) {
            dev = qdev_new("cxd90014-campig");
            qdev_prop_set_uint64(dev, "base", pig[i].base);
            /* Sgc1 SG + Iif, docs/RE/emulator/RE_CAPTURE_COMPLETION.md §5 */
            qdev_prop_set_bit(dev, "input-unit", pig[i].irq == 35);
            qdev_prop_set_bit(dev, "v60", s->v60);
            sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
            sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, pig[i].base);
            sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0,
                               pic[GIC_ID(pig[i].irq)]);
            qdev_connect_gpio_out(dev, 0, i < 2 ?
                                  qdev_get_gpio_in(aif[i], 0) :
                                  qdev_get_gpio_in(sif, 0));
            if (i < 2) {
                pig_unit[i] = dev;
            } else {
                for (int k = 0; k < 2; k++) {
                    qdev_connect_gpio_out_named(
                        dev, "oneshot", k,
                        qdev_get_gpio_in_named(pig_unit[k],
                                               "follow-oneshot", 0));
                }
                qdev_connect_gpio_out_named(
                    dev, "long-sg-active", 0,
                    qdev_get_gpio_in_named(pig_unit[0],
                                           "hold-armed-completion", 0));
            }
        }
    }

    /* ---- SA DSP cores, "null SA" (docs/RE/emulator/RE_SA_DSP.md §5) ----
     * Four cores (av-cam accessors 43923E74..43924660), each with source
     * A/B/C interrupts.  A GO completes on source A with factor 0x01; B and
     * C are wired but never raised.  ID strings from the task-44 compare
     * table 4391B334.  These blocks were on the io-f0 register file before;
     * the clock/reset block 0xF3400000 stays there. */
    {
        static const struct {
            hwaddr base; int irq[3]; const char *id;
        } sa[] = {
            { 0xF34A0000, { 51, 52, 53 }, "ZMA0V1.0SA5_V1.0" },
            { 0xF34B0000, { 54, 55, 56 }, "ZMA1V1.0SA5_V1.0" },
            { 0xF34C0000, { 61, 62, 63 }, "SA0_V1.0SA5_V1.0" },
            { 0xF35C0000, { 64, 65, 66 }, "SA1_V1.0SA5_V1.0" },
        };
        DeviceState *apollo_source = NULL;
        for (int i = 0; i < ARRAY_SIZE(sa); i++) {
            dev = qdev_new("cxd90014-sa");
            qdev_prop_set_uint32(dev, "index", i);
            qdev_prop_set_uint64(dev, "base", sa[i].base);
            qdev_prop_set_string(dev, "core-id", sa[i].id);
            if (s->movie_play) {
                qdev_prop_set_bit(dev, "avc-decode", true);
                qdev_prop_set_bit(dev, "aac-decode", true);
            }
            object_property_set_link(OBJECT(dev), "still-aif",
                                     OBJECT(still_aif), &error_fatal);
            if (ccnr_still) {
                object_property_set_link(OBJECT(dev), "pipeline-aif",
                                         OBJECT(ccnr_still), &error_fatal);
            }
            if (i == 0) {
                apollo_source = dev;
                object_property_set_link(OBJECT(dev), "sweep-aif",
                                         OBJECT(sweep_aif), &error_fatal);
            } else if (i == 2) {
                object_property_set_link(OBJECT(dev), "apollo-source",
                                         OBJECT(apollo_source), &error_fatal);
            }
            sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
            sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, sa[i].base);
            for (int k = 0; k < 3; k++) {
                sysbus_connect_irq(SYS_BUS_DEVICE(dev), k,
                                   pic[GIC_ID(sa[i].irq[k])]);
            }
        }
    }

    /* Start code search units of the stock AVCHD player (0005 report) */
    if (s->movie_play) {
        sysbus_create_simple("cxd90014-scs", 0xF3490200, NULL);
        sysbus_create_simple("cxd90014-scs", 0xF3590200, NULL);
    }

    /* Debug view of guest frame buffers in a QEMU window (no MMIO; the
     * firmware cannot see it).  -M ...,fb=addr,w,h,stride,fmt[;...] or at
     * run time: qom-set /machine/fbview fb "..." */
    dev = qdev_new("a5k-fbview");
    object_property_add_child(OBJECT(ms), "fbview", OBJECT(dev));
    object_property_set_str(OBJECT(dev), "fb", s->fb ? s->fb :
                            "0x8F758000,640,480,1280,rgb565", &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);

    /* av-cam memory DMA, 2 x 8 channels, GIC 173..188 */
    for (int u = 0; u < 2; u++) {
        dev = qdev_new("cxd90014-mdma");
        if (u == 1 && s->movie_scene) {
            object_property_set_link(OBJECT(dev), "movie-rc",
                                     OBJECT(sweep_aif), &error_fatal);
        }
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF0102000 + u * 0x1000);
        for (int c = 0; c < 8; c++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(dev), c,
                               pic[GIC_ID(173 + u * 8 + c)]);
        }
        if (u == 0 && s->lens_ekit) {
            /*
             * E-mount lens HLE (docs/RE/emulator/RE_LENS_EMOUNT.md 9.7): UART1 bytes
             * through mdma ch0/ch1, handshake P5.4 -> P0.5, P2.11 -> P2.10
             */
            DeviceState *mdma = dev;
            s->lens_dev = qdev_new("a5k-lens");
            object_property_set_link(OBJECT(s->lens_dev), "mdma", OBJECT(mdma),
                                     &error_fatal);
            object_property_set_link(OBJECT(s->lens_dev), "uart",
                                     OBJECT(s->lens_uart), &error_fatal);
            sysbus_realize_and_unref(SYS_BUS_DEVICE(s->lens_dev), &error_fatal);
            object_property_set_link(OBJECT(s->opd_dev), "lens",
                                     OBJECT(s->lens_dev), &error_fatal);
            if (object_property_get_bool(OBJECT(s->lens_dev), "autofocus",
                                         &error_fatal)) {
                dev = qdev_new("cxd90014-afe");
                object_property_set_link(OBJECT(dev), "lens",
                                         OBJECT(s->lens_dev), &error_fatal);
                sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
                sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3021000);
            }
            qdev_connect_gpio_out_named(s->gpio, "out", 5 * 32 + 4,
                                        qdev_get_gpio_in(s->lens_dev, 0));
            qdev_connect_gpio_out_named(s->gpio, "out", 2 * 32 + 11,
                                        qdev_get_gpio_in(s->lens_dev, 1));
            qdev_connect_gpio_out(s->lens_dev, 0,
                                  qdev_get_gpio_in(s->gpio, 0 * 32 + 5));
            qdev_connect_gpio_out(s->lens_dev, 1,
                                  qdev_get_gpio_in(s->gpio, 2 * 32 + 10));
        }
    }

    /* DDR controller (IRAM sleep code, docs/RE/emulator/RE_REBOOT.md 4.3) */
    sysbus_create_simple("cxd90014-ddrc", 0xF0104000, NULL);

    /* DMP SMAPH-S30 GPU (grm_gles.ko + libObj rm_*), GIC 76 */
    sysbus_create_simple("dmp-smaph-s30", 0xF1000000, pic[GIC_ID(76)]);

    /* BOSS LDEC LZ77 decoder (memory mode, /dev/ldec), GIC 171 */
    dev = qdev_new("cxd90014-ldec");
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF2903000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, 0xF0020000);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(171)]);

    /* BOSS mem-to-mem DMA: two units of four channels, GIC 189..196 */
    for (int u = 0; u < 2; u++) {
        dev = qdev_new("cxd90014-dmac");
        sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF0000000 + u * 0x10000);
        for (int c = 0; c < 4; c++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(dev), c,
                               pic[GIC_ID(189 + u * 4 + c)]);
        }
    }

    /* Everything not yet modelled: a logging register file (reads back
     * the last value written, -d unimp shows every access), underneath the
     * real models at priority -1000. */
    if (s->movie_play) {
        /* The player's clock is the sound output of AudioIp channel 1. */
        object_register_sugar_prop("cxd90014-regfile",
                                   "audioip-monitor-playback", "on", true);
    }
    a5k_regfile("io-f0", 0xF0000000, 0x08000000);
    a5k_regfile("io-f8", 0xF8000000, 0x00100000);
    a5k_regfile("io-fa", 0xFA000000, 0x04000000);
    a5k_regfile("io-38", 0x38000000, 0x00100000);
    create_unimplemented_device("a5k.nandc", 0x10000000, 0x10000);

    /* USB device side (docs/RE/emulator/RE_USB_DEVICE_CONTROLLER.md): F_USB20HDC UDC
     * 0xF0210000 (GIC 227), its HDMAC 0xF0204000 (GIC 228/229, error only)
     * and the VBUS/ID glue 0xF2920000 (+0x10, GIC 232/233).  The A5KU
     * virtual cable is the device's "chardev" (usb-socket=HOST:PORT, or
     * -global cxd90014-usbhdc.chardev=ID); no client = no cable. */
    dev = qdev_new("cxd90014-usbhdc");
    object_property_add_child(OBJECT(ms), "usbhdc", OBJECT(dev));
    if (s->usb_socket) {
        g_autofree char *spec = g_strdup_printf(
            "tcp:%s,server=on,wait=off,nodelay=on", s->usb_socket);
        Chardev *chr = qemu_chr_new("a5k-usb", spec, NULL);
        if (!chr) {
            error_report("usb-socket=%s: cannot create the chardev",
                         s->usb_socket);
            exit(1);
        }
        qdev_prop_set_chr(dev, "chardev", chr);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF0210000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, 0xF0204000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 2, 0xF2920000);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(227)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1, pic[GIC_ID(228)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 2, pic[GIC_ID(229)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 3, pic[GIC_ID(232)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 4, pic[GIC_ID(233)]);

    /* HDMI TX core 0xF2A24000 (hdmi.ko, polled, no IRQ) and CEC
     * 0xF3C10000 (cec.ko); -M hdmi=on plugs the cable (default off = no
     * cable, stock).  TMDS active drives the VPH line output, shown on
     * QEMU console 1 (docs/RE/emulator/RE_HDMI.md section 4.2). */
    dev = qdev_new("cxd90014-hdmi");
    object_property_add_child(OBJECT(ms), "hdmi-tx", OBJECT(dev));
    if (s->hdmi_edid) {
        qdev_prop_set_string(dev, "edid", s->hdmi_edid);
    }
    object_property_set_bool(OBJECT(dev), "hpd", s->hdmi, &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF2A24000);
    qdev_connect_gpio_out(dev, 0, qdev_get_gpio_in_named(vph, "hdmi-tmds", 0));
    s->hdmi_tx = dev;
    dev = qdev_new("cxd90014-cec");
    object_property_add_child(OBJECT(ms), "cec", OBJECT(dev));
    object_property_set_bool(OBJECT(dev), "connected", s->hdmi, &error_fatal);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xF3C10000);
    s->cec = dev;

    a5k_wifi_init(s, pic);

    /* clock generators (PLL lock / self-clearing update request) */
    static const hwaddr clkgen[] = {
        0xF2A01000, 0xF2A02000, 0xF2A11000, 0xF2A12000, 0xF2A21000,
        0xF2A22000, 0xF2901000, 0xF2A31000, 0xF2A32000,
    };
    for (int i = 0; i < ARRAY_SIZE(clkgen); i++) {
        DeviceState *d = qdev_new("cxd90014-regfile");
        qdev_prop_set_string(d, "name", "clkgen");
        qdev_prop_set_uint64(d, "base", clkgen[i]);
        qdev_prop_set_bit(d, "clkgen", true);
        sysbus_realize_and_unref(SYS_BUS_DEVICE(d), &error_fatal);
        sysbus_mmio_map_overlap(SYS_BUS_DEVICE(d), 0, clkgen[i], -500);
    }

    /* NAND subsystem: controller regs (GIC 172) + ARM7 sub-CPU I/O (170) */
    dev = qdev_new("cxd90014-nand");
    if (s->nand_file) {
        qdev_prop_set_string(dev, "file", s->nand_file);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0x00020000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, 0x00011000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 2, 0xF2900000);    /* clkrst3 */
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, pic[GIC_ID(172)]);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1, pic[GIC_ID(170)]);

    /* Provisioning window: a host image (e.g. backup/NAND.BIN, the logical
     * /dev/nflasha) exposed read-only at PA 0x40000000 for the factory-style
     * programming initramfs (emulator/provision).  Absent in normal runs. */
    int64_t prov_len = 0;
    if (s->provision) {
        prov_len = get_image_size(s->provision);
        if (prov_len <= 0 || prov_len > 0x3F000000) {
            error_report("sony-a5000: bad provision image %s", s->provision);
            exit(1);
        }
        /* layout: +0 "A5KP" magic, +4 image length, +0x1000 image */
        memory_region_init_rom(&s->prov_rom, NULL, "a5k.provision",
                               ROUND_UP(prov_len, 4096) + 0x1000,
                               &error_fatal);
        memory_region_add_subregion(sysmem, 0x40000000, &s->prov_rom);
        uint8_t *rp = memory_region_get_ram_ptr(&s->prov_rom);
        memcpy(rp, "A5KP", 4);
        stl_le_p(rp + 4, prov_len);
        if (load_image_size(s->provision, rp + 0x1000,
                            prov_len) != prov_len) {
            error_report("sony-a5000: cannot read %s", s->provision);
            exit(1);
        }
    }

    /* preload=FILE@ADDR[;FILE@ADDR...]: raw images placed in RAM before
     * the kernel starts (bootloader duties, see docs/BOOT.md) */
    if (s->preload) {
        g_auto(GStrv) items = g_strsplit(s->preload, ";", -1);
        for (int i = 0; items[i]; i++) {
            char *at = strrchr(items[i], '@');
            uint64_t addr;
            if (!at || qemu_strtou64(at + 1, NULL, 0, &addr) < 0) {
                error_report("sony-a5000: bad preload item '%s'", items[i]);
                exit(1);
            }
            *at = 0;
            if (load_image_targphys(items[i], addr, 64 * MiB) < 0) {
                error_report("sony-a5000: cannot preload %s", items[i]);
                exit(1);
            }
        }
    }

    /*
     * Hand-off word 0x800210E4 (read by udate_init_clock through Backup
     * 0x00FA00A5; docs/RE/emulator/RE_RTC.md sections 2, 5, 7.3).  The factory page in
     * data/handoff_80021000.bin has 1, which makes udate mark the clock
     * UNSET and libObj start the first-boot area/date/time setup on every
     * boot.  A normal power-on with a retained clock presents 0
     * [hypothesis: the bootloader derives it from the micro's "RTC lost"
     * status]; rtc-lost=on keeps 1 (backup battery lost).  The preloaded
     * ROM blob is patched, so every reset presents the same value.
     */
    {
        uint32_t *w = rom_ptr(A5K_HANDOFF_RTC_LOST, 4);
        if (w) {
            *w = cpu_to_le32(s->rtc_lost ? 1 : 0);
        } else if (s->rtc_lost) {
            error_report("sony-a5000: rtc-lost=on needs the hand-off page "
                         "(preload=...@0x80021000)");
            exit(1);
        }
    }

    /* ---- load firmware images ----
     * Kernel, initrd and the kemco command line are (re)written on every
     * reset by a5k_boot_reset() (none of them lies in a ROM blob):
     *  - stage 2: the loader descriptor "A5KB" at PA 0x80027000 is valid ->
     *    the kernel/initrd that stage 1 read from the emulated NAND are
     *    moved into place (what the Sony bootloader does);
     *  - otherwise (power-on, reboot): boot -kernel with the stage-1 loader
     *    initramfs (-M ...,loader=) or the -initrd given. */
    if (!ms->kernel_filename) {
        error_report("sony-a5000: -kernel vmlinux.bin is required");
        exit(1);
    }
    gsize len;
    if (!g_file_get_contents(ms->kernel_filename, (gchar **)&s->kernel,
                             &len, NULL)) {
        error_report("sony-a5000: cannot load kernel %s", ms->kernel_filename);
        exit(1);
    }
    s->kernel_len = len;
    const char *ird = s->loader ? s->loader : ms->initrd_filename;
    if (ird) {
        if (!g_file_get_contents(ird, (gchar **)&s->initrd, &len, NULL) ||
            len > 8 * MiB) {
            error_report("sony-a5000: cannot load initrd %s", ird);
            exit(1);
        }
        s->initrd_len = len;
    }
    g_autofree char *dbg = NULL;
    const char *cmd = a5k_default_cmdline;
    const char *con = a5k_console_token(s);
    if (ms->kernel_cmdline && *ms->kernel_cmdline) {
        cmd = ms->kernel_cmdline;
    } else if (con) {
        const char token[] = "console=ttynull";
        const char *pos = strstr(a5k_default_cmdline, token);
        if (pos) {
            dbg = g_strdup_printf("%.*s%s%s",
                                  (int)(pos - a5k_default_cmdline),
                                  a5k_default_cmdline, con,
                                  pos + sizeof(token) - 1);
            cmd = dbg;
        }
    }
    if (prov_len) {
        s->cmdline = g_strdup_printf("%s a5k.provlen=0x%" PRIx64, cmd, prov_len);
    } else {
        s->cmdline = g_strdup(cmd);
    }
    /*
     * shoot-mode=<name>: there is no mode-dial hardware (docs/RE/emulator/RE_MODE_DIAL.md);
     * the shooting mode is a soft dial persisted in Backup (exposure-mode
     * 0x1070009, dial position 0x10708BF), read live by getRecViewFromDial and
     * applied by the on-screen mode-dial selector via
     * requestModelExecute("model/CAMERA", 0x10, {0x12A}).  The board cannot
     * write Backup, so it passes the values the selector would have written to
     * the stage-1 loader, which sets them in the RAM Backup copy
     * (a5kcopy -bkset) exactly like the persisted dial.  Default unset = stock
     * (token absent, cmdline byte-identical). */
    if (s->shoot_mode_set) {
        char *old = s->cmdline;
        s->cmdline = g_strdup_printf("%s a5kmodeset=%02x%02x", old,
                                     s->shoot_mode_enum, s->shoot_mode_dial);
        g_free(old);
    }
    a5k_write_atags(s->cmdline, s->initrd_len);
    s->init_done.notify = a5k_init_done;
    qemu_add_machine_init_done_notifier(&s->init_done);
    a5k_write_stub();
    a5k_write_smp_stub();
}

static bool a5k_get_warmres(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->warm_resume;
}

static void a5k_set_warmres(Object *o, bool v, Error **errp)
{
    A5K_MACHINE(o)->warm_resume = v;
}

static bool a5k_get_wifi(Object *o, Error **errp)
{
    return !A5K_MACHINE(o)->wifi_off;
}

static void a5k_set_wifi(Object *o, bool v, Error **errp)
{
    A5K_MACHINE(o)->wifi_off = !v;
}

static bool a5k_get_rtclost(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->rtc_lost;
}

static void a5k_set_rtclost(Object *o, bool v, Error **errp)
{
    A5K_MACHINE(o)->rtc_lost = v;
}

static char *a5k_get_wbisnap(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->wbi_snapshot);
}
static void a5k_set_wbisnap(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->wbi_snapshot);
    A5K_MACHINE(o)->wbi_snapshot = g_strdup(v);
}

static char *a5k_get_nfc(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->nfc);
}

static void a5k_set_nfc(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->nfc);
    A5K_MACHINE(o)->nfc = g_strdup(v);
}

static char *a5k_get_usbsock(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->usb_socket);
}

static void a5k_set_usbsock(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->usb_socket);
    A5K_MACHINE(o)->usb_socket = g_strdup(v);
}

static char *a5k_get_lens(Object *o, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    return g_strdup(s->lens ? s->lens : "none");
}

static void a5k_set_lens(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->lens);
    A5K_MACHINE(o)->lens = g_strdup(v);
}

static bool a5k_get_dbgcon(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->debug_console;
}

static void a5k_set_dbgcon(Object *o, bool v, Error **errp)
{
    A5K_MACHINE(o)->debug_console = v;
}

static char *a5k_get_console(Object *o, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    return g_strdup(s->console ? s->console : "ttynull");
}

static void a5k_set_console(Object *o, const char *v, Error **errp)
{
    if (strcmp(v, "ttynull") && strcmp(v, "ttyAM1") && strcmp(v, "ttyAM0")) {
        error_setg(errp, "console=%s: expected ttynull, ttyAM1 or ttyAM0", v);
        return;
    }
    g_free(A5K_MACHINE(o)->console);
    A5K_MACHINE(o)->console = g_strdup(v);
}

static char *a5k_get_shellsock(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->shell_socket);
}

static void a5k_set_shellsock(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->shell_socket);
    A5K_MACHINE(o)->shell_socket = g_strdup(v);
}

static char *a5k_get_smcf(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->submicro_file);
}

static void a5k_set_smcf(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->submicro_file);
    A5K_MACHINE(o)->submicro_file = g_strdup(v);
}

/*
 * Debug only: "submicro-poke" = "IDX=VAL" patches one byte of the replayed
 * slot-A frame at run time (qom-set /machine submicro-poke 30=0x08), CRC
 * recomputed.  Used to locate which slot-A fields carry which inputs; never
 * set by default.
 */
static bool a5k_get_yc_codec(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->yc_codec;
}

static void a5k_set_yc_codec(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->yc_codec = enabled;
}

static bool a5k_get_v60(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->v60;
}

static void a5k_set_v60(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->v60 = enabled;
}

static bool a5k_get_movie_play(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->movie_play;
}

static void a5k_set_movie_play(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->movie_play = enabled;
}

static bool a5k_get_flash_prefire(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->flash_prefire;
}

static void a5k_set_flash_prefire(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->flash_prefire = enabled;
}

static bool a5k_get_flash_light(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->flash_light;
}

static void a5k_set_flash_light(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->flash_light = enabled;
    A5K_MACHINE(o)->flash_main = -1;
}

static bool a5k_get_ca_exposure_data(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->ca_exposure_data;
}

static void a5k_set_ca_exposure_data(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->ca_exposure_data = enabled;
}

static bool a5k_get_ca_exposure_hold(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->ca_exposure_hold;
}

static void a5k_set_ca_exposure_hold(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->ca_exposure_hold = enabled;
}

static void a5k_flash_recharge(Object *o, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &A5K_MACHINE(o)->flash_recharge, errp);
}

static void a5k_sd_write_us(Object *o, Visitor *v, const char *name,
                            void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &A5K_MACHINE(o)->sd_write_us, errp);
}

static void a5k_get_raw_exposure_reference(Object *o, Visitor *v,
                                           const char *name, void *opaque,
                                           Error **errp)
{
    visit_type_uint16(v, name, &A5K_MACHINE(o)->raw_exposure_reference, errp);
}

static void a5k_set_raw_exposure_reference(Object *o, Visitor *v,
                                           const char *name, void *opaque,
                                           Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    uint16_t value;

    if (s->still_aif) {
        error_setg(errp, "%s must be set before machine initialization",
                   name);
        return;
    }
    if (!visit_type_uint16(v, name, &value, errp)) {
        return;
    }
    if (value && (value < CXD_AIF_RAW_TV_MIN || value > CXD_AIF_RAW_TV_MAX)) {
        error_setg(errp, "%s must be zero or between 0x%x and 0x%x", name,
                   CXD_AIF_RAW_TV_MIN, CXD_AIF_RAW_TV_MAX);
        return;
    }
    s->raw_exposure_reference = value;
}

static bool a5k_get_ccnr_gray(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->ccnr_gray;
}

static bool a5k_get_movie_scene(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->movie_scene;
}

static void a5k_set_movie_scene(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->movie_scene = enabled;
}

static void a5k_set_ccnr_gray(Object *o, bool enabled, Error **errp)
{
    A5K_MACHINE(o)->ccnr_gray = enabled;
}

/* "hdmi" can be changed at run time (qom-set /machine hdmi on): hot-plug */
static bool a5k_get_hdmi(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->hdmi;
}

static void a5k_set_hdmi(Object *o, bool v, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    s->hdmi = v;
    if (s->hdmi_tx) {
        object_property_set_bool(OBJECT(s->hdmi_tx), "hpd", v, errp);
        object_property_set_bool(OBJECT(s->cec), "connected", v, errp);
    }
}

/*
 * SD card removed / inserted at run time: the slot's card switch is seen
 * by the SoC (SYSCTL +0x10 bit 24, active low) and by the sub-micro (slot A
 * byte 2 bit 4), both as at boot.  The SD host side is the medium of the
 * if=sd drive: remove it with HMP "eject -f sd0" before "sd-card off", put
 * it back with "change sd0 FILE" before "sd-card on" (tools/a5kkey.py
 * card out|in does both).  docs/RE/emulator/RE_EMULATOR_FIDELITY.md
 * section 8.
 */
static bool a5k_get_ac_power(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->ac_power;
}

static void a5k_set_ac_power(Object *o, bool value, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    s->ac_power = value;
    s->ac_power_override = true;
}

static bool a5k_get_sdcard(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->sd_card;
}

static bool a5k_get_sd_write_protect(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->sd_write_protect;
}

static void a5k_set_sd_write_protect(Object *o, bool value, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);

    s->sd_write_protect = value;
    if (s->sysctl) {
        object_property_set_bool(OBJECT(s->sysctl), "sd-write-protect",
                                 value, errp);
    }
}

static void a5k_set_sdcard(Object *o, bool v, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);

    if (!s->sysctl) {               /* -M sd-card=off: before machine init */
        s->sd_card_boot_off = !v;
        return;
    }
    s->sd_card = v;
    if (s->sysctl) {
        object_property_set_bool(OBJECT(s->sysctl), "card-in", v, errp);
    }
    if (s->submicro_frames) {
        if (v) {
            s->submicro_frames[2] |= 0x10;
        } else {
            s->submicro_frames[2] &= ~0x10;
        }
        a5k_submicro_crc(s->submicro_frames);
        info_report("sony-a5000: SD card %s", v ? "inserted" : "removed");
    }
}

static char *a5k_get_hdmiedid(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->hdmi_edid);
}

static void a5k_set_hdmiedid(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->hdmi_edid);
    A5K_MACHINE(o)->hdmi_edid = g_strdup(v);
}

static char *a5k_get_smpoke(Object *o, Error **errp)
{
    return g_strdup("");
}

static void a5k_set_smpoke(Object *o, const char *v, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    char *e;
    unsigned long idx = strtoul(v, &e, 0);
    if (*e != '=' || idx >= 126 || !s->submicro_frames) {
        error_setg(errp, "submicro-poke: expected IDX=VAL, IDX < 126");
        return;
    }
    s->submicro_frames[idx] = strtoul(e + 1, NULL, 0);
    a5k_submicro_crc(s->submicro_frames);
}

/* Debug only: "gpio-poke" = "PORT.PIN=LEVEL" drives an external GPIO input
 * (qom-set /machine gpio-poke 0.1=1); used to identify unmodelled inputs. */
static char *a5k_get_gpoke(Object *o, Error **errp)
{
    return g_strdup("");
}

static void a5k_set_gpoke(Object *o, const char *v, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    unsigned port, pin, level;
    if (sscanf(v, "%u.%u=%u", &port, &pin, &level) != 3 || port >= 18 ||
        pin >= 32 || !s->gpio) {
        error_setg(errp, "gpio-poke: expected PORT.PIN=LEVEL");
        return;
    }
    qemu_set_irq(qdev_get_gpio_in(s->gpio, port * 32 + pin), level);
}

static bool a5k_get_smc(Object *o, Error **errp)
{
    return A5K_MACHINE(o)->submicro;
}

static void a5k_set_smc(Object *o, bool v, Error **errp)
{
    A5K_MACHINE(o)->submicro = v;
}

static char *a5k_get_fb(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->fb);
}

static void a5k_set_fb(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->fb);
    A5K_MACHINE(o)->fb = g_strdup(v);
}

static char *a5k_get_loader(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->loader);
}

static void a5k_set_loader(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->loader);
    A5K_MACHINE(o)->loader = g_strdup(v);
}

static char *a5k_get_orientation_inputs(Object *o, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);

    return g_strdup_printf("%c%c", s->orientation_inputs & 1 ? 'h' : 'l',
                           s->orientation_inputs & 2 ? 'h' : 'l');
}

static void a5k_set_orientation_inputs(Object *o, const char *value,
                                       Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);

    if (strlen(value) != 2 || !strchr("lh", value[0]) ||
        !strchr("lh", value[1])) {
        error_setg(errp, "orientation-inputs expects ll, lh, hl or hh");
        return;
    }
    s->orientation_inputs = (value[0] == 'h') | ((value[1] == 'h') << 1);
    if (s->adc[0]) {
        a5k_apply_orientation_inputs(s);
    }
}

static char *a5k_get_poff(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->poff);
}

static void a5k_set_poff(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->poff);
    A5K_MACHINE(o)->poff = g_strdup(v);
}

/*
 * shoot-mode: the a5000 has no physical mode dial; the shooting mode is a soft
 * dial.  Each name maps to the pair the on-screen mode-dial selector
 * (viewUnified8 ViewModeDialGuide / PAS_ModeDial) persists: the exposure-mode
 * enum (Backup 0x1070009, = model/CAMERA param 0x12A) and the dial position
 * (Backup 0x10708BF, mapped to the RecView by getRecViewFromDial).  Values are
 * from the selector's own writes (viewUnified8 sub_2B8C8 cases 0x1C..0x20);
 * p (enum 1) and m (enum 4) are verified on the OSD, a/s inferred from the
 * P-A-S-M case order, scn (enum 6) is the camera's default.  docs/RE/emulator/RE_MODE_DIAL.md.
 */
static const struct {
    const char *name;
    uint8_t exp_enum;   /* Backup 0x1070009 */
    uint8_t dial_pos;   /* Backup 0x10708BF */
} a5k_shoot_modes[] = {
    { "p",   1, 2 },    /* Program Auto      (verified: OSD "P")  */
    { "a",   2, 3 },    /* Aperture Priority (inferred)           */
    { "s",   3, 4 },    /* Shutter Priority  (inferred)           */
    { "m",   4, 5 },    /* Manual Exposure   (verified: OSD "M")  */
    { "scn", 6, 1 },    /* Scene Selection   (verified: default)  */
};

static char *a5k_get_shootmode(Object *o, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);
    return g_strdup(s->shoot_mode ? s->shoot_mode : "");
}

static void a5k_set_shootmode(Object *o, const char *v, Error **errp)
{
    A5KMachineState *s = A5K_MACHINE(o);

    for (size_t i = 0; i < ARRAY_SIZE(a5k_shoot_modes); i++) {
        if (!strcasecmp(v, a5k_shoot_modes[i].name)) {
            g_free(s->shoot_mode);
            s->shoot_mode = g_strdup(a5k_shoot_modes[i].name);
            s->shoot_mode_enum = a5k_shoot_modes[i].exp_enum;
            s->shoot_mode_dial = a5k_shoot_modes[i].dial_pos;
            s->shoot_mode_set = true;
            return;
        }
    }
    error_setg(errp, "shoot-mode=%s: expected p, a, s, m or scn", v);
}

static char *a5k_get_preload(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->preload);
}

static void a5k_set_preload(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->preload);
    A5K_MACHINE(o)->preload = g_strdup(v);
}

static char *a5k_get_nand(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->nand_file);
}

static void a5k_set_nand(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->nand_file);
    A5K_MACHINE(o)->nand_file = g_strdup(v);
}

static char *a5k_get_prov(Object *o, Error **errp)
{
    return g_strdup(A5K_MACHINE(o)->provision);
}

static void a5k_set_prov(Object *o, const char *v, Error **errp)
{
    g_free(A5K_MACHINE(o)->provision);
    A5K_MACHINE(o)->provision = g_strdup(v);
}

static void a5k_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    object_class_property_add_bool(oc, "ac-power", a5k_get_ac_power,
                                   a5k_set_ac_power);
    object_class_property_set_description(oc, "ac-power",
        "Report AC power when on or battery power when off through slot A");
    object_class_property_add_bool(oc, "submicro", a5k_get_smc, a5k_set_smc);
    object_class_property_set_description(oc, "submicro",
        "Sub-micro (power micro) HLE replaying the real camera's frames");
    object_class_property_add_str(oc, "submicro-frames", a5k_get_smcf,
                                  a5k_set_smcf);
    object_class_property_add_str(oc, "gpio-poke", a5k_get_gpoke,
                                  a5k_set_gpoke);
    object_class_property_set_description(oc, "gpio-poke",
        "Debug: PORT.PIN=LEVEL drives an external GPIO input");
    object_class_property_add_str(oc, "submicro-poke", a5k_get_smpoke,
                                  a5k_set_smpoke);
    object_class_property_set_description(oc, "submicro-poke",
        "Debug: IDX=VAL patches a byte of the replayed slot-A frame");
    object_class_property_add_str(oc, "fb", a5k_get_fb, a5k_set_fb);
    object_class_property_set_description(oc, "fb",
        "Debug frame-buffer view: addr,w,h,stride,fmt[;...]");
    object_class_property_add_str(oc, "loader", a5k_get_loader,
                                  a5k_set_loader);
    object_class_property_set_description(oc, "loader",
        "Stage-1 loader initramfs (bootloader NAND duties), see docs/BOOT.md");
    object_class_property_add_str(oc, "orientation-inputs",
                                  a5k_get_orientation_inputs,
                                  a5k_set_orientation_inputs);
    object_class_property_set_description(oc, "orientation-inputs",
        "Orientation ADC stimuli (channels 6/7): ll (default), lh, hl, hh");
    object_class_property_add_str(oc, "poff", a5k_get_poff, a5k_set_poff);
    object_class_property_set_description(oc, "poff",
        "auto|restart|off: what the sub-micro does when the power-off line "
        "p0.10 drops (default auto = follow the off data the CPU sent: "
        "power cycle or stay off)");
    object_class_property_add_str(oc, "preload", a5k_get_preload,
                                  a5k_set_preload);
    object_class_property_set_description(oc, "preload",
        "FILE@ADDR[;FILE@ADDR...] raw images placed in RAM at boot");
    object_class_property_add_str(oc, "shoot-mode", a5k_get_shootmode,
                                  a5k_set_shootmode);
    object_class_property_set_description(oc, "shoot-mode",
        "Power up in this shooting mode instead of SCN: p|a|s|m|scn.  The "
        "a5000 has no mode-dial hardware; this pre-sets the soft dial in the "
        "RAM Backup copy via the loader (docs/RE/emulator/RE_MODE_DIAL.md).  Default "
        "unset = stock (whatever Backup holds)");
    object_class_property_add(oc, "raw-exposure-reference", "uint16",
                              a5k_get_raw_exposure_reference,
                              a5k_set_raw_exposure_reference, NULL, NULL);
    object_class_property_set_description(oc, "raw-exposure-reference",
        "Synthetic PGM/PPM still RAW reference Tv code (default 0, disabled)");
    object_class_property_add_str(oc, "nand", a5k_get_nand, a5k_set_nand);
    object_class_property_set_description(oc, "nand",
        "Raw NAND backing file (created erased if missing)");
    object_class_property_add_str(oc, "provision", a5k_get_prov,
                                  a5k_set_prov);
    object_class_property_set_description(oc, "provision",
        "Logical NAND image exposed at PA 0x40000000 for programming");
    object_class_property_add_bool(oc, "debug-console", a5k_get_dbgcon,
                                   a5k_set_dbgcon);
    object_class_property_set_description(oc, "debug-console",
        "Alias for console=ttyAM1 (root shell on UART2, UI still runs)");
    object_class_property_add_str(oc, "console", a5k_get_console,
                                  a5k_set_console);
    object_class_property_set_description(oc, "console",
        "Kernel console: ttynull (stock, default), ttyAM1 (UART2 = third "
        "-serial: stock init root shell, UI runs) or ttyAM0 (UART0: "
        "early-boot log only, conflicts with av-cam, the UI does not "
        "start)");
    object_class_property_add_str(oc, "shell-socket", a5k_get_shellsock,
                                  a5k_set_shellsock);
    object_class_property_set_description(oc, "shell-socket",
        "HOST:PORT TCP server on UART2 (when no third -serial is given); "
        "implies console=ttyAM1");

    object_class_property_add_bool(oc, "wifi", a5k_get_wifi, a5k_set_wifi);
    object_class_property_set_description(oc, "wifi",
        "AR6003 SDIO Wi-Fi module on mmc1 (default on = stock hardware); "
        "-nic/-netdev + -global ar6003-sdio.netdev=ID give it a network, "
        "ar6003-sdio.aps= the virtual APs (docs/RE/emulator/RE_WIFI.md)");
    object_class_property_add_bool(oc, "rtc-lost", a5k_get_rtclost,
                                   a5k_set_rtclost);
    object_class_property_set_description(oc, "rtc-lost",
        "Clock backup lost: hand-off word 0x800210E4 = 1 (first-boot "
        "area/date/time setup)");
    object_class_property_add_bool(oc, "warm-resume", a5k_get_warmres,
                                   a5k_set_warmres);
    object_class_property_set_description(oc, "warm-resume",
        "Resume a warm off (idle power save, power lever) from the kept DDR "
        "image like the real camera (HOT boot); off = always cold power-on");
    object_class_property_add_str(oc, "wbi-snapshot", a5k_get_wbisnap,
                                  a5k_set_wbisnap);
    object_class_property_set_description(oc, "wbi-snapshot",
        "Directory holding the factory WBI RAM snapshot (ram.bin + map.tsv, "
        "device-private, decompressed by tools/wbi.py): a cold power-on then "
        "restores that snapshot into DDR and resumes it (boot mode 11 SS, "
        "~1 s) like the real camera instead of a full cold boot "
        "(docs/RE/emulator/RE_WARM_RESUME.md). The snapshot bytes are loaded at runtime "
        "and never committed");
    object_class_property_add_str(oc, "lens", a5k_get_lens, a5k_set_lens);
    object_class_property_set_description(oc, "lens",
        "E-mount lens: none (empty mount, default) or ekit (detect low, "
        "power ack, handshake and the a5k-lens serial HLE)");

    object_class_property_add_bool(oc, "sd-card", a5k_get_sdcard,
                                   a5k_set_sdcard);
    object_class_property_set_description(oc, "sd-card",
        "SD slot card switch at run time (qom-set /machine sd-card on|off); "
        "pair with HMP eject -f sd0 / change sd0 FILE for the medium");
    object_class_property_add_bool(oc, "sd-write-protect",
                                   a5k_get_sd_write_protect,
                                   a5k_set_sd_write_protect);
    object_class_property_set_description(oc, "sd-write-protect",
        "SD slot write-protect tab (default off; set before card insertion)");
    object_class_property_add_bool(oc, "yc-codec", a5k_get_yc_codec,
                                   a5k_set_yc_codec);
    object_class_property_set_description(oc, "yc-codec",
        "live-view / movie layer as 2:1 compressed YC 4:2:2 (colour panel)");
    object_class_property_add_bool(oc, "movie-play", a5k_get_movie_play,
                                   a5k_set_movie_play);
    object_class_property_set_description(oc, "movie-play",
        "decode stock movie playback with the host's ffmpeg");
    object_class_property_add_bool(oc, "v60", a5k_get_v60, a5k_set_v60);
    object_class_property_set_description(oc, "v60",
        "engine V at 59.94 Hz as on the camera (needed for movie recording)");
    object_class_property_add_bool(oc, "flash-prefire", a5k_get_flash_prefire,
                                   a5k_set_flash_prefire);
    object_class_property_add_bool(oc, "ca-exposure-data",
                                   a5k_get_ca_exposure_data,
                                   a5k_set_ca_exposure_data);
    object_class_property_set_description(oc, "ca-exposure-data",
        "CaptureDataComm from the modelled state (MakerNote 0x9050 "
        "exposure, lens F-number, release mode, flash, count, clock); "
        "default off = zero payload");
    object_class_property_add_bool(oc, "ca-exposure-hold",
                                   a5k_get_ca_exposure_hold,
                                   a5k_set_ca_exposure_hold);
    object_class_property_set_description(oc, "ca-exposure-hold",
        "the micro keeps the shutter open for the requested Tv before "
        "ExposureEndNotify (max 64 s); default off = fixed 10 ms");
    object_class_property_add(oc, "sd-write-us", "uint32",
                              a5k_sd_write_us, a5k_sd_write_us, NULL, NULL);
    object_class_property_set_description(oc, "sd-write-us",
        "time in us the SD card is busy after each write command "
        "(default 10000, 0 = none; docs/RE/emulator/RE_MOVIE_STANDBY.md 6.8)");
    object_class_property_add(oc, "flash-recharge", "uint32",
                              a5k_flash_recharge, a5k_flash_recharge,
                              NULL, NULL);
    object_class_property_set_description(oc, "flash-recharge",
        "flash charging time in ms after a fire (with flash-prefire)");
    object_class_property_set_description(oc, "flash-prefire",
        "flash ready at capture and the prefire command exchange");
    object_class_property_add_bool(oc, "flash-light", a5k_get_flash_light,
                                   a5k_set_flash_light);
    object_class_property_set_description(oc, "flash-light",
        "add the main flash light to the still RAW (with flash-prefire and "
        "cxd90014-aif.raw-source; default off)");
    object_class_property_add_bool(oc, "ccnr-gray", a5k_get_ccnr_gray,
                                   a5k_set_ccnr_gray);
    object_class_property_set_description(oc, "ccnr-gray",
        "CCNR develop path of single-drive stills, luma only (default on); "
        "off = a single-drive still never finishes");
    object_class_property_add_bool(oc, "movie-scene", a5k_get_movie_scene,
                                   a5k_set_movie_scene);
    object_class_property_set_description(oc, "movie-scene",
        "Model Movie live view from the AIF scene through RC, SPICA and APL "
        "(requires yc-codec=on, default off)");
    object_class_property_add_bool(oc, "hdmi", a5k_get_hdmi, a5k_set_hdmi);
    object_class_property_set_description(oc, "hdmi",
        "HDMI cable plugged into a virtual 1080p TV (default off = no "
        "cable); settable at run time for hot-plug. Picture on console 1");
    object_class_property_add_str(oc, "hdmi-edid", a5k_get_hdmiedid,
                                  a5k_set_hdmiedid);
    object_class_property_set_description(oc, "hdmi-edid",
        "128/256-byte EDID file of the virtual TV (default: built-in "
        "generic 1080p60 EDID)");

    object_class_property_add_str(oc, "usb-socket", a5k_get_usbsock,
                                  a5k_set_usbsock);
    object_class_property_set_description(oc, "usb-socket",
        "HOST:PORT of the A5KU USB cable server (docs/RE/emulator/RE_USB_HOST_PATH.md); "
        "a connected client = cable plugged");

    object_class_property_add_str(oc, "nfc", a5k_get_nfc, a5k_set_nfc);
    object_class_property_set_description(oc, "nfc",
        "-chardev id of the NFC virtual phone (line protocol: field on|off, "
        "cmd <hex>, read, tap [ms], status; docs/RE/emulator/RE_NFC.md section 4.4)");

    mc->desc = "Sony ILCE-5000 (CXD90014, Cortex-A5 MPCore)";
    mc->init = a5k_init;
    mc->max_cpus = 4;
    mc->default_cpus = 4;   /* quad Cortex-A5: snapshot log "CPU1..3: shutdown" */
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a5");
    mc->default_ram_size = A5K_DDR_SIZE;
    mc->default_ram_id = "a5k.ddr";
    mc->ignore_memory_transaction_failures = false;
}

static void a5k_instance_init(Object *o)
{
    A5K_MACHINE(o)->sd_write_us = 10000;
    A5K_MACHINE(o)->ccnr_gray = true;
    A5K_MACHINE(o)->warm_resume = true;     /* stock: HOT resume */
}

static const TypeInfo a5k_info = {
    .name = TYPE_A5K_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(A5KMachineState),
    .instance_init = a5k_instance_init,
    .class_init = a5k_class_init,
};

static void a5k_register(void)
{
    type_register_static(&a5k_info);
}
type_init(a5k_register)
