package dev.oein.b2e;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileReader;
import java.io.IOException;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;

/**
 * Read-only snapshot of what the app needs to show. Everything here is read from the
 * app's own (chroot) view of the camera: the card at /mnt/sdcard, the launcher's tmpfs
 * directory at /a5k (native /android/a5k), and /proc. Nothing is written.
 */
final class CamState {
    // App (chroot) view
    static final String CARD = "/mnt/sdcard";
    static final String A5K = CARD + "/A5K";
    static final String RUN = "/a5k";

    /** Card files the launcher cannot run without. */
    static final String[] REQUIRED = {
        "LAUNCH.SH", "MD5SUMS", "A5KSTORE", "EMUNAND.KO", "BKRELOAD.KO", "EMUNAND.BIN", "SETTING.IMG"
    };
    /** Files that must carry an md5 line in MD5SUMS. */
    static final String[] MD5_REQUIRED = {"A5KSTORE", "EMUNAND.KO", "BKRELOAD.KO"};
    static final long STORE_MIN = 1179656L * 512;   // EMUNAND.BIN, launcher NEED
    static final long IMAGE_MIN = (26624L + 8) * 512; // SETTING.IMG, launcher NS + 8

    boolean cardPresent;
    boolean payloadOk;
    String payloadDetail = "";
    boolean uiPayload;          // A5KUI.SO + A5KINJ on the card
    boolean resyncPayload;      // A5KRSYNC.SO on the card
    String rootProblem;         // null = root exec available
    boolean guardLoaded;        // a5k_nandguard resident (possibly INERT, boot/0031)
    boolean guardActive;        // engaged: NAND path patched (GuardStatus)
    boolean guardOwnsCard;      // engaged and the card UP or AWAY (not DETACHED / LATCHED)
    boolean reloadDone;
    boolean resyncDone;
    boolean resyncPending;      // resync.state "WAIT ...": a5kresync.so waits for a shooting screen (launcher exit 5)
    String guardState;          // /proc/a5k_emunand state= (UP / AWAY / DETACHED / LATCHED), null = no node
    String guardWhy;            // its why= (reason of DETACHED / LATCHED / AWAY)
    boolean uiRunning;
    boolean uiStopped;
    boolean launcherBusy;
    String launchStage;         // optional progress from the current launch.lock owner
    String lastResult;          // launcher "result:" line
    String lastReason;          // the launcher's last FAIL / *** line before that result
    int lastExit = -1;
    boolean lastThisBoot;       // the last result is from a start in this boot
    String usbMode;             // USB Connection setting, or null while unread.
    boolean usbModeOk;          // MTP and PC Remote keep the card with the camera.

    /** @param libDir the app's nativeLibraryDir (holds the start wrapper) */
    static CamState read(String libDir) {
        CamState s = new CamState();
        s.readCard();
        s.rootProblem = RootExec.probe();
        if (s.rootProblem == null && !new File(libDir, RootExec.WRAPPER).isFile()) {
            s.rootProblem = "start wrapper " + libDir + "/" + RootExec.WRAPPER + " missing";
        }
        s.readRuntime();
        return s;
    }

    private void readCard() {
        File a5k = new File(A5K);
        String[] top = new File(CARD).list();
        if (a5k.isDirectory()) {
            cardPresent = true;
        } else if (top != null && top.length > 0) {
            cardPresent = true;
            payloadDetail = "카드에 A5K 폴더가 없습니다";
            return;
        } else {
            cardPresent = false;
            return;
        }
        List<String> problems = new ArrayList<String>();
        for (String n : REQUIRED) {
            if (!new File(a5k, n).isFile()) problems.add(n + " 없음");
        }
        File store = new File(a5k, "EMUNAND.BIN");
        if (store.isFile() && store.length() < STORE_MIN) problems.add("EMUNAND.BIN 크기 부족");
        File img = new File(a5k, "SETTING.IMG");
        if (img.isFile() && img.length() < IMAGE_MIN) problems.add("SETTING.IMG 크기 부족");
        List<String> sums = readLines(new File(a5k, "MD5SUMS"), 64);
        for (String need : MD5_REQUIRED) {
            if (sums != null && md5Line(sums, need) == null) problems.add(need + " 체크섬 없음");
        }
        if (sums != null) {
            for (String line : sums) {
                String[] p = line.trim().split("\\s+");
                if (p.length != 2 || p[0].length() != 32) continue;
                File f = new File(a5k, p[1]);
                // optional parts may be absent from the card, but then they are not listed either
                // (mkcard / the card builder lists only what it placed): listed + missing = damaged
                if (!f.isFile()) { problems.add(p[1] + " 없음"); continue; }
                String got = md5(f);
                if (got == null) problems.add(p[1] + " 읽기 실패");
                else if (!got.equalsIgnoreCase(p[0])) problems.add(p[1] + " 손상됨");
            }
        }
        uiPayload = new File(a5k, "A5KUI.SO").isFile() && new File(a5k, "A5KINJ").isFile();
        resyncPayload = new File(a5k, "A5KRSYNC.SO").isFile();
        payloadOk = problems.isEmpty();
        if (!payloadOk) payloadDetail = problems.get(0) + (problems.size() > 1 ? " 외 " + (problems.size() - 1) + "개" : "");
    }

    private void readRuntime() {
        reloadDone = new File(RUN, "bkreload.done").isFile();
        // the guard's state node (docs/RE/boot/0028): one line "state=.. sub=.. ... why=<text>"
        GuardStatus g = GuardStatus.parse(readLines(new File("/proc/modules"), 400),
                readLines(new File("/proc/a5k_emunand"), 2), reloadDone);
        guardLoaded = g.loaded;
        guardActive = g.active;
        guardOwnsCard = g.ownsCard();
        guardState = g.state;
        guardWhy = g.why;
        resyncDone = new File(RUN, "resync.done").isFile();
        List<String> rs = readLines(new File(RUN, "resync.state"), 2);
        resyncPending = !resyncDone && rs != null && !rs.isEmpty() && rs.get(0).startsWith("WAIT");
        // The UI logs "uicore UI running" when it comes up and "loop ended" when it stops (the
        // stop file /a5k/stop asks it to; it deletes that file on the way out). Only the last of
        // the two lines counts. A stopped UI stays injected, so the launcher will not start it
        // again before the next power cycle (LAUNCH.SH step 6, "already injected").
        int ui = uiLogState(new File(RUN, "ui.log"));
        uiStopped = ui == UI_ENDED || new File(RUN, "stop").exists();
        uiRunning = ui == UI_RUNNING && !uiStopped;
        launcherBusy = new File(RUN, "launch.lock").isDirectory();
        if (launcherBusy) {
            List<String> stage = readLines(new File(RUN, "launch.stage"), 1);
            if (stage != null && !stage.isEmpty()) launchStage = stage.get(0);
        }
        readUsbMode();

        // Our own run in this boot: tmpfs b2e.out ("b2e <nonce>", launcher output, "exit=N")
        List<String> out = readLines(new File(RUN, "b2e.out"), 2000);
        String reason = null;
        if (out != null) {
            for (String l : out) {
                if (l.startsWith("exit=")) lastExit = parseInt(l.substring(5));
                if (isReason(l)) reason = l;
                if (l.contains("result: ")) { lastResult = l.substring(l.indexOf("result: ")); lastReason = reason; reason = null; }
            }
            lastThisBoot = lastResult != null || lastExit >= 0;
        }
        if (lastResult == null && cardPresent) {
            // Card log: the last launcher result, possibly from an earlier boot. Since boot/0025 a
            // power-off ENDS a guarded session (the next power-on is stock), so a result from an
            // earlier boot describes a session that is over: say so instead of "up".
            List<String> log = readLines(new File(A5K, "LAUNCH.LOG"), 4000);
            if (log != null) {
                for (String l : log) {
                    if (isReason(l)) reason = l;
                    int i = l.indexOf("result: ");
                    if (i >= 0) { lastResult = l.substring(i); lastReason = reason; reason = null; }
                }
            }
        }
        if (lastReason != null) {
            int i = lastReason.indexOf("FAIL");
            if (i < 0) i = lastReason.indexOf("***");
            if (i >= 0) lastReason = lastReason.substring(i);
        }
        if (lastResult != null && lastExit < 0) {
            int i = lastResult.lastIndexOf("(exit ");
            if (i >= 0) lastExit = parseInt(lastResult.substring(i + 6).replace(")", ""));
        }
    }

    /** The centre key starts (or re-checks) emuNAND + the custom UI. */
    boolean canStart() {
        if (!cardPresent || !payloadOk || rootProblem != null || launcherBusy) return false;
        if (guardLoaded && !guardActive) return false;   // INERT (boot/0031): the launcher refuses until a power cycle
        return guardLoaded || usbMode == null || usbModeOk;   // Auto / Mass Storage: the launcher would refuse
    }

    /** Second action: only the USB channel (a computer can then start the CFW). */
    boolean canStartUsbOnly() {
        return cardPresent && payloadOk && rootProblem == null && !launcherBusy && !guardLoaded
                && new File(A5K, "A5KUSBX.SO").isFile();
    }

    private void readUsbMode() {
        List<String> l = readLines(new File(RUN, RootExec.USB_MODE_FILE), 10);
        if (l == null) return;
        StringBuilder b = new StringBuilder();
        for (String x : l) b.append(x);
        String v = b.toString().replace(" ", "");
        int i = v.indexOf("data:");
        if (i < 0) { usbMode = "알 수 없음 (" + v + ")"; return; }
        String d = v.substring(i + 5);
        if (d.startsWith("03")) { usbMode = "MTP"; usbModeOk = true; }
        else if (d.startsWith("01")) usbMode = "Auto";
        else if (d.startsWith("02")) usbMode = "Mass Storage";
        else if (d.startsWith("04")) { usbMode = "PC Remote"; usbModeOk = true; }
        else usbMode = "알 수 없음 (" + d + ")";
    }

    private static boolean isReason(String l) {
        return l.contains("FAIL") || l.contains("*** ");
    }

    // ---- small helpers ----

    private static String md5Line(List<String> sums, String name) {
        for (String line : sums) {
            String[] p = line.trim().split("\\s+");
            if (p.length == 2 && p[1].equals(name)) return p[0];
        }
        return null;
    }

    static String md5(File f) {
        InputStream in = null;
        try {
            MessageDigest md = MessageDigest.getInstance("MD5");
            in = new FileInputStream(f);
            byte[] buf = new byte[32768];
            int n;
            while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            byte[] d = md.digest();
            StringBuilder b = new StringBuilder();
            for (byte x : d) b.append(String.format("%02x", x & 0xff));
            return b.toString();
        } catch (Exception e) {
            return null;
        } finally {
            if (in != null) try { in.close(); } catch (IOException ignored) { }
        }
    }

    static List<String> readLines(File f, int max) {
        BufferedReader r = null;
        try {
            r = new BufferedReader(new FileReader(f), 8192);
            List<String> out = new ArrayList<String>();
            String l;
            while ((l = r.readLine()) != null) {
                out.add(l);
                if (out.size() > max) out.remove(0);
            }
            return out;
        } catch (IOException e) {
            return null;
        } finally {
            if (r != null) try { r.close(); } catch (IOException ignored) { }
        }
    }

    private static final int UI_NONE = 0, UI_RUNNING = 1, UI_ENDED = 2;

    /** Last UI life-cycle line in ui.log: UI_RUNNING, UI_ENDED or UI_NONE (no log / no line). */
    static int uiLogState(File f) {
        BufferedReader r = null;
        int state = UI_NONE;
        try {
            r = new BufferedReader(new FileReader(f), 8192);
            String l;
            while ((l = r.readLine()) != null) {
                if (l.contains("uicore UI running")) state = UI_RUNNING;
                else if (l.contains("loop ended")) state = UI_ENDED;
            }
        } catch (IOException e) {
            // no log: UI_NONE
        } finally {
            if (r != null) try { r.close(); } catch (IOException ignored) { }
        }
        return state;
    }

    private static int parseInt(String s) {
        try {
            return Integer.parseInt(s.trim());
        } catch (NumberFormatException e) {
            return -1;
        }
    }
}
