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
    String cardDetail = "";
    boolean payloadOk;
    String payloadDetail = "";
    boolean uiPayload;          // A5KUI.SO + A5KINJ on the card
    boolean resyncPayload;      // A5KRSYNC.SO on the card
    String rootProblem;         // null = root exec available
    boolean guardLoaded;
    boolean reloadDone;
    boolean resyncDone;
    boolean uiRunning;
    boolean uiStopped;
    boolean launcherBusy;
    String lastResult;          // launcher "result:" line
    int lastExit = -1;
    String lastWhen = "";       // "this boot" / "LAUNCH.LOG"
    String b2eNote;             // our own command's note (app still open, ...)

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
            cardDetail = "present, " + A5K + " found";
        } else if (top != null && top.length > 0) {
            cardPresent = true;
            cardDetail = "present, but no A5K folder";
            payloadDetail = "no A5K payload on this card";
            return;
        } else {
            cardPresent = false;
            cardDetail = "no card (or the card cannot be read)";
            payloadDetail = "-";
            return;
        }
        List<String> problems = new ArrayList<String>();
        for (String n : REQUIRED) {
            if (!new File(a5k, n).isFile()) problems.add(n + " missing");
        }
        File store = new File(a5k, "EMUNAND.BIN");
        if (store.isFile() && store.length() < STORE_MIN) problems.add("EMUNAND.BIN too small");
        File img = new File(a5k, "SETTING.IMG");
        if (img.isFile() && img.length() < IMAGE_MIN) problems.add("SETTING.IMG too small");
        int checked = 0;
        List<String> sums = readLines(new File(a5k, "MD5SUMS"), 64);
        for (String need : MD5_REQUIRED) {
            if (sums != null && md5Line(sums, need) == null) problems.add("no md5 for " + need);
        }
        if (sums != null) {
            for (String line : sums) {
                String[] p = line.trim().split("\\s+");
                if (p.length != 2 || p[0].length() != 32) continue;
                File f = new File(a5k, p[1]);
                if (!f.isFile()) continue;          // optional parts may be absent
                String got = md5(f);
                if (got == null) problems.add(p[1] + " unreadable");
                else if (!got.equalsIgnoreCase(p[0])) problems.add(p[1] + " md5 mismatch");
                else checked++;
            }
        }
        uiPayload = new File(a5k, "A5KUI.SO").isFile() && new File(a5k, "A5KINJ").isFile();
        resyncPayload = new File(a5k, "A5KRSYNC.SO").isFile();
        payloadOk = problems.isEmpty();
        if (payloadOk) {
            payloadDetail = "OK (" + checked + " files md5-checked; UI " + (uiPayload ? "yes" : "no")
                    + ", resync " + (resyncPayload ? "yes" : "no") + ")";
        } else {
            payloadDetail = "INVALID: " + join(problems);
        }
    }

    private void readRuntime() {
        List<String> mods = readLines(new File("/proc/modules"), 400);
        if (mods != null) {
            for (String m : mods) if (m.startsWith("a5k_nandguard ")) guardLoaded = true;
        }
        reloadDone = new File(RUN, "bkreload.done").isFile();
        resyncDone = new File(RUN, "resync.done").isFile();
        // The UI logs "uicore UI running" when it comes up and "loop ended" when it stops (the
        // stop file /a5k/stop asks it to; it deletes that file on the way out). Only the last of
        // the two lines counts. A stopped UI stays injected, so the launcher will not start it
        // again before the next power cycle (LAUNCH.SH step 6, "already injected").
        int ui = uiLogState(new File(RUN, "ui.log"));
        uiStopped = ui == UI_ENDED || new File(RUN, "stop").exists();
        uiRunning = ui == UI_RUNNING && !uiStopped;
        launcherBusy = new File(RUN, "launch.lock").isDirectory();

        // Our own run in this boot: tmpfs b2e.out ("b2e <nonce>", launcher output, "exit=N")
        List<String> out = readLines(new File(RUN, "b2e.out"), 2000);
        if (out != null) {
            for (String l : out) {
                if (l.startsWith("exit=")) lastExit = parseInt(l.substring(5));
                if (l.contains("result: ")) lastResult = l.substring(l.indexOf("result: "));
                if (l.startsWith("b2e: ")) b2eNote = l.substring(5);
            }
            if (lastResult != null || lastExit >= 0) lastWhen = "this boot";
        }
        if (lastResult == null && cardPresent) {
            // Card log: the last launcher result, possibly from an earlier boot
            List<String> log = readLines(new File(A5K, "LAUNCH.LOG"), 4000);
            if (log != null) {
                for (String l : log) {
                    int i = l.indexOf("result: ");
                    if (i >= 0) lastResult = l.substring(i);
                }
                if (lastResult != null) lastWhen = "LAUNCH.LOG on the card";
            }
        }
        if (lastResult != null && lastExit < 0) {
            int i = lastResult.lastIndexOf("(exit ");
            if (i >= 0) lastExit = parseInt(lastResult.substring(i + 6).replace(")", ""));
        }
    }

    /** What pressing OK would do, or null if it must not be offered. */
    String startOffer() {
        if (!cardPresent || !payloadOk || rootProblem != null) return null;
        if (launcherBusy) return null;
        if (guardLoaded && (uiRunning || !uiPayload) && (resyncDone || !resyncPayload)) {
            return "OK: run the launcher again (everything is up; it only re-checks)";
        }
        if (guardLoaded && uiStopped && (resyncDone || !resyncPayload)) {
            return "OK: run the launcher again (it only re-checks; a stopped UI comes back"
                    + " only after a power cycle and a new start)";
        }
        if (guardLoaded) return "OK: finish the start (emuNAND is up; resync / UI part)";
        return "OK: start emuNAND + custom UI";
    }

    String summary() {
        if (launcherBusy) return "launcher running now";
        if (!guardLoaded) {
            return uiRunning ? "custom UI up, emuNAND NOT up (internal NAND in use)" : "stock (internal NAND, no custom UI)";
        }
        StringBuilder b = new StringBuilder("emuNAND up");
        b.append(reloadDone ? ", settings reloaded" : "");
        b.append(resyncDone ? ", engine re-synced" : ", engine NOT re-synced");
        b.append(uiRunning ? ", custom UI up"
                : uiStopped ? ", custom UI stopped (back after a power cycle and a new start)"
                : ", custom UI not up");
        return b.toString();
    }

    static String exitText(int code) {
        switch (code) {
            case 0: return "everything requested is up (or was already up)";
            case 1: return "failed, camera stock: nothing was changed";
            case 2: return "failed after the guard loaded: NAND stays protected; power off/on returns to stock";
            case 3: return "custom UI not up; emuNAND is unaffected";
            case 4: return "up, but the engine was not re-synced: do not change settings in the stock menu"
                    + " this session (or select a shooting mode first)";
            default: return code < 0 ? "" : "unknown exit code";
        }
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

    private static String join(List<String> l) {
        StringBuilder b = new StringBuilder();
        for (String s : l) {
            if (b.length() > 0) b.append(", ");
            b.append(s);
        }
        return b.toString();
    }
}
