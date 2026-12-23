package dev.oein.b2e;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Process;
import android.util.Log;
import android.util.SparseBooleanArray;
import android.view.KeyEvent;
import android.widget.TextView;

import java.io.File;
import java.util.List;

/**
 * One screen: card / payload / root / running state and the last launcher result.
 *
 * Start (docs/RE/boot/0023 s3):
 *  1. centre: the start wrapper is posted to bootin (native root). The app waits for the
 *     wrapper's first line in tmpfs (proof that it runs as root): the start is ARMED.
 *  2. The user half-presses the shutter. The camera itself leaves the app for its shooting
 *     screen (the app does not take the shutter keys, see notifyAppInfo), broadcasts
 *     ExitCompleted, and ExitCompletedReceiver ends this process.
 *  3. The wrapper sees the process gone and runs LAUNCH.SH, so the launcher starts with the
 *     camera on its shooting screen, as in a start from the root shell. The engine resync
 *     and the custom UI need that screen.
 * Any key that reaches the app while armed (MENU, centre, wheel, PLAY, MOVIE: the declared
 * keys, see notifyAppInfo) cancels: the wrapper is told to stop, then the app closes. MENU
 * when not armed closes the app. Leaving with MENU returns the camera to its menu (stock
 * behaviour for an app that closes itself), which is why the start leaves through the shutter.
 * Nothing starts without the centre press, and nothing runs while the app is open.
 *
 * Session contract (docs/RE/boot/0025, 0027): switching the camera off (lever or auto power-off)
 * ENDS a guarded session; the next power-on is a stock boot and the app is opened again to
 * continue with the card (the card keeps the settings and files of the earlier sessions).
 */
public class MainActivity extends Activity {
    static final String TAG = "b2e";
    private static final int SCAN_ENTER = 232;   // control wheel centre (ISV_KEY_ENTER)
    private static final int SCAN_MENU = 514;    // MENU (ISV_KEY_MENU)
    private static final int SCAN_DOWN = 108;    // control wheel down (ISV_KEY_DOWN): USB channel only
    private static final int SCAN_S1_1 = 516;    // shutter half-press (ISV_KEY_S1_1), and S1_2 / S2 below
    private static final int SCAN_S1_2 = 517;
    private static final int SCAN_S2 = 518;
    private static final int CONFIRM_MS = 8000;  // wait for the wrapper's first line

    private enum Phase { IDLE, POSTED, ARMED }

    private final Handler handler = new Handler();
    private final SparseBooleanArray pressed = new SparseBooleanArray();
    private TextView text;
    private volatile CamState state;
    private String message = "";
    private int refreshes;
    private Phase phase = Phase.IDLE;
    private long nonce;
    private long sentAt;
    private String parts;          // null = the launcher's default (emuNAND + UI + USB channel)

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        text = new TextView(this);
        text.setTypeface(Typeface.MONOSPACE);
        text.setTextSize(13);
        text.setTextColor(Color.WHITE);
        text.setBackgroundColor(Color.BLACK);
        text.setPadding(16, 12, 16, 12);
        text.setText("emuNAND launcher\n\nreading the card ...");
        setContentView(text);
    }

    @Override
    protected void onResume() {
        super.onResume();
        notifyAppInfo();
        normalAutoPowerOff();
        RootExec.exec(RootExec.usbModeCommand());     // read-only; the result is picked up below
        refresh();
        if (phase == Phase.ARMED) handler.postDelayed(armedPoll, 1000);
    }

    @Override
    protected void onPause() {
        super.onPause();
        pressed.clear();
        handler.removeCallbacksAndMessages(null);
        if (phase == Phase.POSTED) phase = Phase.IDLE;   // not confirmed: keys work again on return
    }

    // ---- state ----

    private void refresh() {
        new Thread(new Runnable() {
            public void run() {
                final CamState s = CamState.read(getApplicationInfo().nativeLibraryDir);
                runOnUiThread(new Runnable() {
                    public void run() {
                        state = s;
                        render();
                        boolean again = (s.launcherBusy || s.usbMode == null) && phase == Phase.IDLE && refreshes++ < 20;
                        if (again) handler.postDelayed(new Runnable() {
                            public void run() { refresh(); }
                        }, s.launcherBusy ? 3000 : 1000);
                    }
                });
            }
        }, "b2e-state").start();
    }

    private void render() {
        CamState s = state;
        StringBuilder b = new StringBuilder();
        b.append("emuNAND launcher (boot2emuNAND)\n\n");
        if (s == null) {
            b.append("reading the card ...\n");
            text.setText(b.toString());
            return;
        }
        b.append("Card     : ").append(s.cardDetail).append('\n');
        b.append("Payload  : ").append(s.payloadDetail).append('\n');
        b.append("Root     : ").append(s.rootProblem == null ? "available (bootin)" : "NOT available: " + s.rootProblem).append('\n');
        b.append("Now      : ").append(s.summary()).append('\n');
        b.append("USB      : ").append(s.usbMode == null ? "reading ..." : s.usbModeOk
                ? s.usbMode
                : s.usbMode + " — select MTP or PC Remote before starting emuNAND").append('\n');
        if (s.lastResult != null || s.lastExit >= 0) {
            b.append("Last run : ").append(s.lastWhen).append('\n');
            if (s.lastResult != null) b.append("  ").append(s.lastResult).append('\n');
            if (s.lastReason != null && (s.lastExit != 0 || s.lastResult == null || !s.lastResult.contains("(exit 0)")))
                b.append("  reason: ").append(s.lastReason.length() > 150 ? s.lastReason.substring(0, 147) + "..." : s.lastReason).append('\n');
            if (s.lastExit >= 0) b.append(s.lastEarlierBoot ? "  then: exit " : "  exit ").append(s.lastExit).append(": ")
                    .append(CamState.exitText(s.lastExit)).append('\n');
        }
        if (s.b2eNote != null && phase == Phase.IDLE) b.append("Note     : ").append(s.b2eNote).append('\n');
        b.append('\n');
        if (message.length() > 0) b.append(message).append("\n\n");
        switch (phase) {
            case POSTED:
                break;
            case ARMED:
                b.append("[shutter half-press] go to the shooting screen and start\n");
                b.append("[any other key] cancel (nothing is started)\n");
                break;
            default:
                String offer = s.startOffer();
                String usbOnly = s.usbOnlyOffer();
                if (offer != null) {
                    b.append("[centre] ").append(offer).append('\n');
                    if (usbOnly != null) b.append("[down]   ").append(usbOnly).append('\n');
                    if (!s.guardLoaded) b.append("Switching the camera off (or auto power-off) ends the session;\n"
                            + "after switching on, open this app again: the card keeps your settings and files.\n");
                } else if (s.guardLoaded && !s.guardActive) {
                    b.append("The guard module is resident but not engaged: nothing can start in this boot.\n"
                            + "Switch the camera off and on, then open this app again.\n");
                } else if (!s.cardPresent) {
                    b.append("No card: nothing to start. The camera stays stock.\n");
                } else if (s.payloadOk && s.rootProblem == null && !s.launcherBusy && !s.guardLoaded
                        && s.usbMode != null && !s.usbModeOk) {
                    b.append("USB Connection is ").append(s.usbMode).append(": the launcher would refuse.\n"
                            + "Select MTP or PC Remote in MENU > Setup > USB Connection, then open this app again.\n");
                } else if (!s.payloadOk) {
                    b.append("The card payload is not usable: nothing will be started.\n");
                } else if (s.rootProblem != null) {
                    b.append("No root path: nothing can be started from this app.\n");
                } else if (s.launcherBusy) {
                    b.append("The launcher is running; wait for it to finish.\n");
                }
                b.append("[MENU]   close\n");
        }
        text.setText(b.toString());
    }

    // ---- start ----

    private void arm(boolean usbOnly) {
        CamState s = state;
        if (phase != Phase.IDLE || s == null) return;
        if (usbOnly ? s.usbOnlyOffer() == null : s.startOffer() == null) return;
        parts = usbOnly ? "usbx" : null;
        int pid = Process.myPid();
        nonce = System.currentTimeMillis();
        String cmd;
        try {
            cmd = RootExec.launcherCommand(getApplicationInfo().nativeLibraryDir, pid, nonce, parts);
        } catch (IllegalStateException e) {
            message = "internal error: " + e.getMessage();
            render();
            return;
        }
        Log.i(TAG, "arm: " + cmd);
        int rc = RootExec.exec(cmd);
        if (rc != 0) {
            message = "The root command was NOT accepted (code " + rc + "). Nothing was started; the camera is unchanged.";
            render();
            return;
        }
        phase = Phase.POSTED;
        sentAt = System.currentTimeMillis();
        message = "Command posted to bootin; waiting for it to answer ...";
        render();
        handler.postDelayed(confirm, 250);
    }

    private boolean outHas(String line, boolean prefix) {
        List<String> out = CamState.readLines(new File(CamState.RUN, "b2e.out"), 50);
        if (out == null) return false;
        if (!out.isEmpty() && !out.get(0).equals("b2e " + nonce)) return false;   // another run
        for (String l : out) if (prefix ? l.startsWith(line) : l.equals(line)) return true;
        return false;
    }

    private final Runnable confirm = new Runnable() {
        public void run() {
            if (outHas("b2e " + nonce, false)) {
                Log.i(TAG, "arm: confirmed after " + (System.currentTimeMillis() - sentAt) + " ms");
                phase = Phase.ARMED;
                message = parts != null
                        ? "ARMED: USB channel only (the camera stays stock).\n"
                        + "Half-press the shutter; the channel is loaded on the shooting screen\n"
                        + "within seconds. A computer (MTP, a5k_usbx.py with the card's key) can\n"
                        + "then read the status and start the CFW. Result: A5K/LAUNCH.LOG."
                        : "ARMED (the start command runs as root and waits for this app to close).\n"
                        + "Half-press the shutter: the camera goes to the shooting screen and the\n"
                        + "start runs there. Then wait without pressing buttons until the custom UI\n"
                        + "is up (up to about 2 min; MENU then opens the custom menu). The result\n"
                        + "line is written to A5K/LAUNCH.LOG on the card. The session lasts until\n"
                        + "the camera is switched off; then open this app again after switching on.";
                render();
                handler.postDelayed(armedPoll, 1000);
            } else if (System.currentTimeMillis() - sentAt > CONFIRM_MS) {
                Log.i(TAG, "arm: no answer after " + CONFIRM_MS + " ms");
                phase = Phase.IDLE;
                message = "No answer from the root command after " + (CONFIRM_MS / 1000) + " s: nothing has started.\n"
                        + "(If it runs late it waits for this app to close; MENU then still cancels it.)";
                render();
            } else {
                handler.postDelayed(this, 250);
            }
        }
    };

    /** While armed: the wrapper gives up by itself if the app stays open too long. */
    private final Runnable armedPoll = new Runnable() {
        public void run() {
            if (phase != Phase.ARMED) return;
            if (outHas("b2e: app still open", true)) {
                phase = Phase.IDLE;
                message = "The start timed out (the shutter was not half-pressed): nothing was started.";
                refresh();
                return;
            }
            handler.postDelayed(this, 1000);
        }
    };

    private void cancelAndClose() {
        int rc = RootExec.exec(RootExec.cancelCommand());
        Log.i(TAG, "cancel: rc " + rc);
        phase = Phase.IDLE;
        exitApp();
    }

    // ---- keys ----

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        int scan = event.getScanCode();
        if (event.getRepeatCount() == 0) Log.i(TAG, "key down scan=" + scan + " code=" + keyCode);
        pressed.put(scan, true);
        return true;    // every key that reaches the app is handled here
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        int scan = event.getScanCode();
        if (!pressed.get(scan)) return true;     // released key pressed before we came to the front
        pressed.delete(scan);
        if (scan == SCAN_S1_1 || scan == SCAN_S1_2 || scan == SCAN_S2) {
            // The shutter belongs to the camera (it leaves the app for the shooting screen), but
            // the half-press can ALSO reach the app while the camera is leaving it (measured:
            // "onChange: state = 4", then "key down scan=516" in the app). Never act on it.
            Log.i(TAG, "shutter key scan=" + scan + " ignored (" + phase + ")");
            return true;
        }
        if (phase == Phase.ARMED) {
            // Leaving through a key other than the shutter would run the launcher with the
            // camera elsewhere (playback, movie, menu). Every other key that reaches the app cancels.
            Log.i(TAG, "armed: key scan=" + scan + " code=" + keyCode + " -> cancel");
            cancelAndClose();
            return true;
        }
        if (scan == SCAN_MENU || keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_MENU
                || keyCode == KeyEvent.KEYCODE_DEL) {
            if (phase == Phase.IDLE) exitApp();
            return true;
        }
        if (scan == SCAN_ENTER || keyCode == KeyEvent.KEYCODE_DPAD_CENTER || keyCode == KeyEvent.KEYCODE_ENTER) {
            arm(false);
            return true;
        }
        if (scan == SCAN_DOWN || keyCode == KeyEvent.KEYCODE_DPAD_DOWN) {
            arm(true);
            return true;
        }
        return true;
    }

    /**
     * Tell the camera's app manager which activity is in front and which keys it takes,
     * exactly as the camera's own app list does (logcat "pkey key[0] = KEY_LANC ..."). With
     * this "pkey" list the camera keeps the keys outside it: a shutter half-press makes the
     * camera itself leave the app for its shooting screen (DAConnectionManagerService state 4
     * -> finishComp -> ExitCompleted). Wheel/centre and MENU still reach the app. Without a
     * "pkey" list the camera hands every key to the app, the shutter included (measured,
     * boot/0023 s3). KEY_PLAY and KEY_MOVREC are declared as well (b2e-7) so that PLAY and
     * MOVIE reach the app (where they cancel an armed start) instead of making the camera leave
     * the app for playback / movie recording with the start armed (docs/RE/boot/0027).
     */
    private void notifyAppInfo() {
        Intent i = new Intent("com.android.server.DAConnectionManagerService.AppInfoReceive");
        i.putExtra("package_name", getComponentName().getPackageName());
        i.putExtra("class_name", getComponentName().getClassName());
        i.putExtra("pkey", new String[] {
            "KEY_LANC", "KEY_EVF", "KEY_MENU", "KEY_AFMF", "KEY_FN", "KEY_SK1", "KEY_SK2",
            "KEY_PLAY", "KEY_MOVREC"});
        sendBroadcast(i);
    }

    /**
     * Put the camera's auto power-off back to normal. The Application List sets "APO/SPECIAL"
     * (logcat "APO/SPECIAL -> call MSS_fakey_start, and set to APOMgr"), and that setting
     * outlives the app: without this broadcast the camera never powered off by itself after
     * the app had closed (measured, boot/0023 s4).
     */
    private void normalAutoPowerOff() {
        Intent i = new Intent("com.android.server.DAConnectionManagerService.apo");
        i.putExtra("apo_info", "APO/NORMAL");
        sendBroadcast(i);
    }

    /**
     * Close the app. The camera's own framework class android.app.DAConnectionManager (not
     * in the SDK) has finish(), the call the camera's app list uses to hand the screen back
     * to the camera; the camera then shows the menu the app was opened from and broadcasts
     * ExitCompleted, and ExitCompletedReceiver ends this process. Without that class (not a
     * Sony camera) the app only goes back to the home activity.
     */
    private void exitApp() {
        try {
            Class<?> c = Class.forName("android.app.DAConnectionManager");
            Object dam = c.getConstructor(Context.class).newInstance(this);
            c.getMethod("finish").invoke(dam);
            Log.i(TAG, "exit: DAConnectionManager.finish()");
            return;
        } catch (Throwable t) {
            Log.i(TAG, "exit: DAConnectionManager not usable (" + t + "), going home");
        }
        finish();
        startActivity(new Intent(Intent.ACTION_MAIN)
                .addCategory(Intent.CATEGORY_HOME)
                .setFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
    }
}
