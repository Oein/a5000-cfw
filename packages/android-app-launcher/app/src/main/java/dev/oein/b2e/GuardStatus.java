package dev.oein.b2e;

import java.util.List;

/**
 * What the emuNAND guard (a5k_nandguard.ko) is doing, from what the app can read. Pure Java (no
 * Android classes), tested on the host by app/src/test/java/dev/oein/b2e/GuardStatusTest.java.
 *
 * Three levels (docs/RE/boot/0028, 0031):
 * - loaded: the module is resident (/proc/modules). A load refused while a card bio was still in
 *   flight leaves it resident but INERT: nothing patched, stock NAND path, no /proc/a5k_emunand and
 *   no "SHADOW active" line. Resident alone does not mean the NAND is protected.
 * - active: the guard is engaged. Proof: the state node /proc/a5k_emunand, which the module creates
 *   last at a successful load. When that node could not be created the launcher accepts the dmesg
 *   line "SHADOW active" instead; the app does not read dmesg, so the tmpfs marker bkreload.done
 *   (written in this boot only after the launcher passed that check) stands in for it.
 * - ownsCard: engaged and the node says UP or AWAY. DETACHED and LATCHED end the card part of the
 *   session: the NAND stays protected, but the card is no longer written.
 */
final class GuardStatus {
    static final String MODULE = "a5k_nandguard";

    final boolean loaded;
    final boolean active;
    final String state;   // node state= (UP / AWAY / DETACHED / LATCHED), null = no node or no field
    final String why;     // node why= (reason of DETACHED / LATCHED / AWAY), "" when absent

    private GuardStatus(boolean loaded, boolean active, String state, String why) {
        this.loaded = loaded;
        this.active = active;
        this.state = state;
        this.why = why;
    }

    /**
     * @param modules    lines of /proc/modules, or null when unreadable
     * @param node       lines of /proc/a5k_emunand, or null when the node does not exist
     * @param reloadDone the launcher's tmpfs marker bkreload.done exists
     */
    static GuardStatus parse(List<String> modules, List<String> node, boolean reloadDone) {
        boolean resident = node != null;
        if (modules != null) {
            for (String m : modules) if (m.startsWith(MODULE + " ")) resident = true;
        }
        String state = null, why = "";
        if (node != null && !node.isEmpty()) {
            // one line "state=.. sub=.. ... why=<text>"; why is last and may contain spaces
            String l = node.get(0);
            int i = l.indexOf("state="), w = l.indexOf(" why=");
            if (i >= 0) {
                int e = l.indexOf(' ', i);
                state = l.substring(i + 6, e < 0 ? l.length() : e);
            }
            if (w >= 0) why = l.substring(w + 5).trim();
        }
        return new GuardStatus(resident, node != null || (resident && reloadDone), state, why);
    }

    /** Resident but not engaged (boot/0031): the camera is stock until the next power cycle. */
    boolean inert() {
        return loaded && !active;
    }

    boolean ownsCard() {
        return active && ("UP".equals(state) || "AWAY".equals(state));
    }
}
