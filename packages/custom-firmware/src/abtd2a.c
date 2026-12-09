/*
 * abtd2a — trigger D2A (the engine SDCom session / "Scalar active" state 5) from a
 * STANDALONE process via the camera's Arbiter (ABT), with NO im.elf view object.
 *
 * This is Phase A of the rung-② replacement bring-up
 * (packages/custom-firmware/docs/REPLACEMENT_BRINGUP_SEQUENCE.md §1), and the executable
 * form of the sdcom/0007 §6 experiment #3.
 *
 * RE basis — docs/RE/sdcom/0007 "The D2A trigger is the Arbiter":
 *   D2A is NOT an SDCom message. im.elf's ScalarView emits an Arbiter SET_A; the arbiter
 *   worker (OSAL queue 21562385) dispatches it to the ScalarDaemon (registered as arbiter
 *   resource 0x1540432), which runs onD2ARequested -> openSDCom() -> state 5.
 *   ABT_set_state() is exported by libarbiter_proxy.so and the receiver does NO sender
 *   authentication, so any process can emit SET_A. The arbiter must be in a receptive
 *   state (2/4); from cold (state 1) send BOOT_CMP(6) first.
 *
 *   Command ids:  1=SET_D  2=SET_A  3=APP_INFO  4=ANDROID_EXIT  5=EXIT_CMP  6=BOOT_CMP
 *   Wire (ABT_set_state_0 @b74): 436-byte OSAL msg to queue 21562385, type tag 9568289,
 *   +0 cmd, +4 category, +8/+136/+264 = func/param/env strings, +392 = 10-dword key blob.
 *
 * IMPORTANT (brick-0, CLAUDE.md §1): this writes NO flash. It only posts a volatile OSAL
 * message; a reboot fully recovers. Emulator-first — run it in QEMU before any device use.
 *
 * NOTE (emulator finding, sdcom/0007 §6): arbiter.so + libScalarDaemon.so are hosted
 * INSIDE im.elf. So while im.elf runs, this external SET_A reaches im.elf's arbiter worker
 * (tests cross-process D2A trigger). For a true im.elf-free replacement (rung ②) the
 * replacement must itself host arbiter.so + libScalarDaemon.so first (see the init-order
 * RE); this tool is the trigger primitive, not the whole ② host.
 *
 * Signature is taken from sdcom/0007 §5 (INFERRED from the decompile):
 *   int ABT_set_state(int cmd, int cat, const char *func, const char *param,
 *                     const char *env, const void *blob40, int tag);
 *
 * ⭐ Emulator-verified (2026-12-09): a STANDALONE process emits SET_A with rc=0.
 *   `ABT_set_state from libarbiter_proxy.so` / `ABT_set_state(cmd=6)=0` / `(cmd=2)=0`.
 *   This empirically confirms sdcom/0007's "no sender authentication" — the arbiter
 *   accepts SET_A from a process that is not im.elf/ScalarView.
 *
 * ⭐ ABT_set_state is a BIONIC/Android-side export (/android/system/lib/libarbiter_proxy.so),
 *   NOT a glibc-native one: /usr/lib/arbiter.so does NOT export it. So this tool must be
 *   built as an ANDROID (NDK/bionic) binary — a glibc build cannot dlopen the bionic proxy.
 *   This matches how Android system_server drives the arbiter. (For a glibc-native trigger
 *   one would instead post the raw 436-byte OSAL message to queue 0x1490211 directly.)
 *
 * Build (bionic, a5k-ndk docker, NDK r10e): the Android linker on this platform is at
 *   /android/system/bin/linker (the native /system is the firmware partition, not Android):
 *     NDK=/opt/android-ndk-r10e; PLAT=$NDK/platforms/android-9/arch-arm
 *     DEV=packages/custom-binary-app/sysroot-android/lib
 *     arm-linux-androideabi-gcc -march=armv7-a -mthumb -mfpu=vfpv3-d16 -mfloat-abi=softfp -O2 \
 *       --sysroot=$PLAT -DANDROID -nostdlib \
 *       -Wl,--dynamic-linker=/android/system/bin/linker -Wl,-z,nocopyreloc \
 *       -L$DEV -Wl,-rpath-link,$DEV $PLAT/usr/lib/crtbegin_dynamic.o \
 *       -o abtd2a abtd2a.c -ldl -lc $(arm-linux-androideabi-gcc -print-libgcc-file-name) \
 *       $PLAT/usr/lib/crtend_android.o
 * Deploy to RAM tmpfs /android/a5k/ and run:
 *     LD_LIBRARY_PATH=/android/system/lib ./abtd2a --boot
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define ABT_TAG        9568289      /* OSAL msg-type tag, fixed (sdcom/0007 §5) */
#define ABT_SET_D      1
#define ABT_SET_A      2
#define ABT_APP_INFO   3
#define ABT_EXIT       4
#define ABT_EXIT_CMP   5
#define ABT_BOOT_CMP   6

typedef int (*abt_set_state_fn)(int cmd, int cat, const char *func,
                                const char *param, const char *env,
                                const void *blob, int tag);

/* ABT_set_state is exported by the BIONIC libarbiter_proxy.so (verified path first).
 * The glibc-native /usr/lib/arbiter.so does NOT export it — kept only as a last resort
 * in case a future build links it statically. */
static const char *kCandidates[] = {
    "/android/system/lib/libarbiter_proxy.so",   /* emulator-verified export */
    "libarbiter_proxy.so",                        /* via LD_LIBRARY_PATH */
    "/system/lib/libarbiter_proxy.so",            /* alt Android mount */
    "/usr/lib/arbiter.so",                        /* native worker (no export; fallback) */
    0
};

static abt_set_state_fn resolve(void **hout) {
    int i;
    for (i = 0; kCandidates[i]; i++) {
        void *h = dlopen(kCandidates[i], RTLD_NOW | RTLD_GLOBAL);
        if (!h) continue;
        abt_set_state_fn f = (abt_set_state_fn)dlsym(h, "ABT_set_state");
        if (f) { fprintf(stderr, "abtd2a: ABT_set_state from %s\n", kCandidates[i]); *hout = h; return f; }
        dlclose(h);
    }
    return 0;
}

static int emit(abt_set_state_fn f, int cmd, int cat) {
    unsigned char blob[40];                 /* 10-dword key blob; zero is accepted */
    memset(blob, 0, sizeof blob);
    int rc = f(cmd, cat, "a5kcfw", "a5kcfw", "", blob, ABT_TAG);
    fprintf(stderr, "abtd2a: ABT_set_state(cmd=%d cat=%d) = %d\n", cmd, cat, rc);
    return rc;
}

int main(int argc, char **argv) {
    int cmd = ABT_SET_A, cat = 2, do_boot = 0;
    void *h = 0;
    abt_set_state_fn f;
    int rc, i;
    for (i = 1; i < argc; i++) {
        if      (!strcmp(argv[i], "--boot"))  do_boot = 1;      /* send BOOT_CMP(6) first (cold arbiter) */
        else if (!strcmp(argv[i], "--cmd") && i + 1 < argc) cmd = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cat") && i + 1 < argc) cat = atoi(argv[++i]);
        else { fprintf(stderr,
            "usage: abtd2a [--boot] [--cmd N] [--cat N]\n"
            "  default: SET_A(2) cat 2; --boot sends BOOT_CMP(6) first.\n"
            "  After success, a separate SDCom client (platform/a5000 camera_sdcom) should\n"
            "  connect to queue 0x1540432 and return 0 (daemon reached state 5).\n");
            return 2; }
    }

    f = resolve(&h);
    if (!f) { fprintf(stderr, "abtd2a: ABT_set_state not found (is libarbiter_proxy.so present?)\n"); return 1; }

    if (do_boot) emit(f, ABT_BOOT_CMP, cat);   /* move arbiter state 1 -> 2 + flush deferred queue */
    rc = emit(f, cmd, cat);                    /* SET_A -> state 2->4 -> onD2ARequested -> state 5 */

    fprintf(stderr, "abtd2a: done. Verify the ScalarDaemon reached state 5 (a client connect\n"
                    "        to 0x1540432 now returns 0), with im.elf NOT emitting SET_A.\n");
    return rc < 0 ? 1 : 0;
}
