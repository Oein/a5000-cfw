package dev.oein.b2e;

/**
 * One-shot native-root command through the camera's own bootin.elf (libb2erootexec.so,
 * see jni/b2e_rootexec.c). The command runs as root in the native namespace, outside the
 * /android chroot, so Android paths are written /android/... there. Fire and forget: no
 * exit code or output comes back; the command reports through files in tmpfs
 * (/android/a5k, which the app sees as /a5k).
 */
final class RootExec {
    /** bootin copies at most 256 bytes including the NUL. */
    static final int MAX_LEN = 255;

    private static Throwable loadError;

    static {
        try {
            System.loadLibrary("b2erootexec");
        } catch (Throwable t) {
            loadError = t;
        }
    }

    private RootExec() {}

    private static native int nativeProbe();

    private static native int nativeExec(String command);

    /** null = available; otherwise a one-line reason. */
    static String probe() {
        if (loadError != null) return "libb2erootexec.so not loadable: " + loadError;
        int rc = nativeProbe();
        if (rc == 0) return null;
        if (rc == -1) return "/system/lib/libosal_uipc.so not loadable";
        return "libosal_uipc.so lacks osal_valloc_msg_wait/osal_snd_msg";
    }

    /** 0 = the message was queued to bootin; anything else = error code. */
    static int exec(String command) {
        if (loadError != null) return -100;
        return nativeExec(command);
    }

    /** The start wrapper (jni/b2e_start.sh), extracted by the installer into the lib dir. */
    static final String WRAPPER = "libb2estart.so";

    /**
     * The launcher start command: the wrapper script from the app's native library
     * directory, detached (bootin calls system() in its message loop, so the command must
     * return at once). The wrapper writes "b2e <nonce>" first, waits until the app process
     * {@code pid} is gone (unless cancelled) and then runs the card launcher
     * (jni/b2e_start.sh).
     *
     * @param libDir the app's nativeLibraryDir as the app sees it (inside the chroot)
     */
    static String launcherCommand(String libDir, int pid, long nonce, String parts) {
        String c = "/bin/sh /android" + libDir + "/" + WRAPPER + " " + pid + " " + nonce
                + (parts != null ? " " + parts : "") + " </dev/null >/dev/null 2>&1 &";
        if (c.length() > MAX_LEN) throw new IllegalStateException("command too long: " + c.length());
        return c;
    }

    /** File (app view) that usbModeCommand() fills. */
    static final String USB_MODE_FILE = "b2e.usb";

    /**
     * Read-only: the camera's USB Connection setting (Backup 0x0107001F: 01 Auto, 02 Mass
     * Storage, 03 MTP, 04 PC Remote) into tmpfs, through the stock Backup tool (docs/RE/usb/0002).
     */
    static String usbModeCommand() {
        String c = "(/bin/busybox mkdir -p /android/a5k; /usr/bin/bk.elf r 0107001F > /android/a5k/" + USB_MODE_FILE
                + ".tmp 2>&1; /bin/busybox mv -f /android/a5k/" + USB_MODE_FILE + ".tmp /android/a5k/" + USB_MODE_FILE
                + ") </dev/null >/dev/null 2>&1 &";
        if (c.length() > MAX_LEN) throw new IllegalStateException("command too long: " + c.length());
        return c;
    }

    /** Tells a waiting start wrapper to stop without starting anything (tmpfs marker). */
    static String cancelCommand() {
        return "/bin/busybox touch /android/a5k/b2e.cancel";
    }
}
