package dev.oein.b2e;

import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * Host test for GuardStatus, no JUnit (the project has no test dependencies). From the package dir:
 *   javac -d /tmp/b2e-test app/src/main/java/dev/oein/b2e/GuardStatus.java \
 *       app/src/test/java/dev/oein/b2e/GuardStatusTest.java && java -cp /tmp/b2e-test dev.oein.b2e.GuardStatusTest
 */
public final class GuardStatusTest {
    private static int failed;

    private static final List<String> MODS = Arrays.asList(
            "a5k_bkreload 1234 0 - Live 0xbf100000",
            "a5k_nandguard 81920 0 - Live 0xbf000000");
    private static final List<String> MODS_NONE = Arrays.asList("a5k_bkreload 1234 0 - Live 0xbf100000");

    private static List<String> node(String state, String why) {
        // the format of proc_line() in a5k_nandguard.c
        return Collections.singletonList("state=" + state + " sub=- away=0 back=0 dirty=0 odirty=0 wr=12 rd=34"
                + " hdrchk=3 vtok=1 vok=1 hold=0 watch=4 opn=1 base=1 prb=0 awayms=0 nonce=0123456789abcdef"
                + " usb=idle usb_seq=00000000 format=idle why=" + why);
    }

    private static void check(String name, boolean ok) {
        System.out.println((ok ? "PASS " : "FAIL ") + name);
        if (!ok) failed++;
    }

    public static void main(String[] args) {
        GuardStatus g = GuardStatus.parse(MODS_NONE, null, false);
        check("stock: not loaded, not active", !g.loaded && !g.active && !g.inert() && !g.ownsCard() && g.state == null);

        g = GuardStatus.parse(MODS, node("UP", ""), true);
        check("UP: active, owns the card", g.loaded && g.active && !g.inert() && g.ownsCard() && "UP".equals(g.state) && g.why.isEmpty());

        g = GuardStatus.parse(MODS, node("AWAY", "card removed"), true);
        check("AWAY: still owns the card", g.active && g.ownsCard() && "card removed".equals(g.why));

        g = GuardStatus.parse(MODS, node("DETACHED", "different card (nonce mismatch)"), true);
        check("DETACHED: active, card not owned, why with spaces", g.active && !g.ownsCard() && !g.inert()
                && "DETACHED".equals(g.state) && "different card (nonce mismatch)".equals(g.why));

        g = GuardStatus.parse(MODS, node("LATCHED", "dirty backlog full"), true);
        check("LATCHED: active, card not owned", g.active && !g.ownsCard() && "LATCHED".equals(g.state));

        // boot/0031: refused load with a card bio in flight, module resident, no node, no bkreload.done
        g = GuardStatus.parse(MODS, null, false);
        check("INERT: loaded but not active", g.loaded && !g.active && g.inert() && !g.ownsCard() && g.state == null);

        // engaged but proc_init failed: the launcher passed "SHADOW active" and reloaded the settings
        g = GuardStatus.parse(MODS, null, true);
        check("engaged without node: active, state unknown", g.active && !g.inert() && !g.ownsCard() && g.state == null);

        // bkreload.done alone (module not resident) does not make a guard
        g = GuardStatus.parse(MODS_NONE, null, true);
        check("marker without module: not loaded", !g.loaded && !g.active);

        // /proc/modules unreadable but the node exists: the node is only made by an engaged guard
        g = GuardStatus.parse(null, node("UP", ""), false);
        check("node without modules list: active", g.loaded && g.active && g.ownsCard());

        // an empty node read still proves an engaged guard, state unknown
        g = GuardStatus.parse(MODS, Collections.<String>emptyList(), false);
        check("empty node: active, state unknown", g.active && g.state == null && !g.ownsCard());

        // a module whose name only starts with a5k_nandguard is not the guard
        g = GuardStatus.parse(Collections.singletonList("a5k_nandguard_x 1 0 - Live 0"), null, false);
        check("prefix-named module: not loaded", !g.loaded);

        System.out.println(failed == 0 ? "ALL PASS" : failed + " FAILED");
        if (failed != 0) System.exit(1);
    }
}
