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
    String lastResult;          // launcher "result:" line
    String lastReason;          // the launcher's last FAIL / *** line before that result
    int lastExit = -1;
    String lastWhen = "";       // "this boot" / "an earlier boot"
    boolean lastEarlierBoot;    // the last result is from a session that a power-off has ended
    String b2eNote;             // our own command's note (app still open, ...)
    String usbMode;             // USB Connection setting, or null while unread.
    boolean usbModeOk;          // MTP and PC Remote keep the card with the camera.
    boolean uiCopyBlocked;      // UI stopped in this boot: the same .so cannot be loaded again (soname)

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
                // optional parts may be absent from the card, but then they are not listed either
                // (mkcard / the card builder lists only what it placed): listed + missing = damaged
                if (!f.isFile()) { problems.add(p[1] + " listed in MD5SUMS but missing"); continue; }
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
        uiCopyBlocked = uiStopped;
        readUsbMode();

        // Our own run in this boot: tmpfs b2e.out ("b2e <nonce>", launcher output, "exit=N")
        List<String> out = readLines(new File(RUN, "b2e.out"), 2000);
        String reason = null;
        if (out != null) {
            for (String l : out) {
                if (l.startsWith("exit=")) lastExit = parseInt(l.substring(5));
                if (isReason(l)) reason = l;
                if (l.contains("result: ")) { lastResult = l.substring(l.indexOf("result: ")); lastReason = reason; reason = null; }
                if (l.startsWith("b2e: ")) b2eNote = l.substring(5);
            }
            if (lastResult != null || lastExit >= 0) lastWhen = "this boot";
        }
        if (lastResult == null && cardPresent) {
            // Card log: the last launcher result, possibly from an earlier boot. Since boot/0025 a
            // power-off ENDS a guarded session (the next power-on is stock), so a result from an
            // earlier boot describes a session that is over: say so instead of "up".
            List<String> log = readLines(new File(A5K, "LAUNCH.LOG"), 4000);
            double resultUp = -1;
            if (log != null) {
                for (String l : log) {
                    if (isReason(l)) reason = l;
                    int i = l.indexOf("result: ");
                    if (i >= 0) { lastResult = l.substring(i); lastReason = reason; reason = null; resultUp = logUptime(l); }
                }
            }
            if (lastResult != null) {
                double now = uptime();
                // the line's uptime is larger than ours: certainly an earlier boot; without the guard
                // engaged (boot/0031: resident is not enough) a launcher result other than "STOCK" cannot be from this boot either
                lastEarlierBoot = (resultUp >= 0 && now >= 0 && resultUp > now)
                        || (!guardActive && lastResult.contains("emuNAND up"));
                lastWhen = lastEarlierBoot ? "an earlier boot (that session ended when the camera was switched off)"
                        : "LAUNCH.LOG on the card";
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

    /** What pressing OK would do, or null if it must not be offered. */
    String startOffer() {
        if (!cardPresent || !payloadOk || rootProblem != null) return null;
        if (launcherBusy) return null;
        if (guardLoaded && !guardActive) return null;   // INERT (boot/0031): the launcher refuses until a power cycle
        if (!guardLoaded && usbMode != null && !usbModeOk) return null;   // the launcher would refuse
        if (guardLoaded && (uiRunning || !uiPayload) && (resyncDone || !resyncPayload)) {
            return "OK: run the launcher again (everything is up; it only re-checks)";
        }
        if (guardLoaded && uiStopped && (resyncDone || !resyncPayload)) {
            return "OK: run the launcher again (it only re-checks; the stopped custom UI cannot be"
                    + " loaded twice in one boot: switch off, switch on, start again)";
        }
        if (guardLoaded) return "OK: finish the start (emuNAND is up; resync / UI part)";
        return "OK: start emuNAND + custom UI";
    }

    /** Second action: only the USB channel (a computer can then start the CFW), or null. */
    String usbOnlyOffer() {
        if (!cardPresent || !payloadOk || rootProblem != null || launcherBusy || guardLoaded) return null;
        if (!new File(A5K, "A5KUSBX.SO").isFile()) return null;
        return "load only the USB channel (stock camera; a computer can then start the CFW)";
    }

    private void readUsbMode() {
        List<String> l = readLines(new File(RUN, RootExec.USB_MODE_FILE), 10);
        if (l == null) return;
        StringBuilder b = new StringBuilder();
        for (String x : l) b.append(x);
        String v = b.toString().replace(" ", "");
        int i = v.indexOf("data:");
        if (i < 0) { usbMode = "unknown (" + v + ")"; return; }
        String d = v.substring(i + 5);
        if (d.startsWith("03")) { usbMode = "MTP"; usbModeOk = true; }
        else if (d.startsWith("01")) usbMode = "Auto";
        else if (d.startsWith("02")) usbMode = "Mass Storage";
        else if (d.startsWith("04")) { usbMode = "PC Remote"; usbModeOk = true; }
        else usbMode = "unknown (" + d + ")";
    }

    private static boolean isReason(String l) {
        return l.contains("FAIL") || l.contains("*** ");
    }

    /** "... up=123.45 ..." in a LAUNCH.LOG line, or -1 */
    private static double logUptime(String l) {
        int i = l.indexOf(" up=");
        if (i < 0) return -1;
        int e = l.indexOf(' ', i + 4);
        try {
            return Double.parseDouble(l.substring(i + 4, e < 0 ? l.length() : e));
        } catch (NumberFormatException ex) {
            return -1;
        }
    }

    private static double uptime() {
        List<String> l = readLines(new File("/proc/uptime"), 2);
        if (l == null || l.isEmpty()) return -1;
        try {
            return Double.parseDouble(l.get(0).trim().split("\\s+")[0]);
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    String summary() {
        if (launcherBusy) return "launcher running now";
        if (guardLoaded && !guardActive) {
            return (uiRunning ? "custom UI up, " : "") + "emuNAND NOT up: the guard module is resident but NOT"
                    + " engaged (its load was refused with a card I/O in flight), internal NAND in use;"
                    + " switch the camera off and on before the next start";
        }
        if (!guardLoaded) {
            if (uiRunning) return "custom UI up, emuNAND NOT up (internal NAND in use)";
            return lastEarlierBoot ? "stock (the last session ended at power-off; start again to continue with the card)"
                    : "stock (internal NAND, no custom UI)";
        }
        StringBuilder b = new StringBuilder(guardOwnsCard ? "emuNAND up" : "emuNAND engaged (NAND protected), card NOT owned");
        b.append(reloadDone ? ", settings reloaded" : "");
        b.append(resyncDone ? ", engine re-synced"
                : resyncPending ? ", engine re-sync pending (it runs by itself once the shooting screen is in front)"
                : ", engine NOT re-synced");
        if (guardState != null) {
            b.append(", card ").append(guardState);
            if ("DETACHED".equals(guardState) || "LATCHED".equals(guardState))
                b.append(" (the card is no longer written; settings changed from now on are lost at power-off")
                        .append(guardWhy != null && guardWhy.length() > 0 ? ": " + guardWhy : "").append(')');
            else if ("AWAY".equals(guardState))
                b.append(" (put the card back within 2 minutes)");
        } else {
            b.append(", card state unknown (no /proc/a5k_emunand)");
        }
        b.append(uiRunning ? ", custom UI up"
                : uiStopped ? ", custom UI stopped (back after switching off and on and starting again)"
                : ", custom UI not up");
        return b.toString();
    }

    static String exitText(int code) {
        switch (code) {
            case 0: return "everything requested is up (or was already up)";
            case 1: return "failed, camera stock: nothing was changed";
            case 2: return "failed after the guard loaded: NAND stays protected; switching off ends the session"
                    + " (see the reason line: if it says NOT to switch off, remove the battery instead)";
            case 3: return "custom UI not up; emuNAND is unaffected";
            case 4: return "up, but the engine was not re-synced: do not change settings in the stock menu"
                    + " this session (or select a shooting mode first)";
            case 5: return "everything is up; the engine re-sync is still pending: it finishes by itself as soon as"
                    + " the shooting screen is in front (close the menu / playback). Not a failure";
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
