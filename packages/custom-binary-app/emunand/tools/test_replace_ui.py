#!/usr/bin/env python3
"""Exercise the real shell startup waits with a deterministic simulated guest."""

from pathlib import Path
import os
import subprocess
import tempfile
import unittest

SOURCE = (Path(__file__).resolve().parent.parent / "launcher" / "REPLACE.SH").read_text()
HELPERS = SOURCE[SOURCE.index("is_tmpfs()"):SOURCE.index("# ---------------------------------------------------------------- entry")]
LOG_START = SOURCE[SOURCE.index("ui_log_start=$(start_of_new_log"):SOURCE.index("until busybox grep -q 'native SD ready'")]
UI_STAGE = SOURCE.split("\nSTEP=ui\n", 1)[1]

GUEST = r"""
scenario=$1
D=$PWD
EH=$D/engine.log
GUARD_NONCE=05f17cba1ad23fd7
sim_nonce=$GUARD_NONCE
tick=0
alive=yes
ready_log='00:00:10.000 inproc: uicore UI running (frameMs=66 secs=0 assets=builtin)'

fail() { printf '%s at tick %s\n' "$*" "$tick"; exit 1; }
log() { printf '%s at tick %s\n' "$*" "$tick"; }
save_log() { :; }

pidof() {
    if [ "$1" = engine_host ] && [ "$alive" = yes ]; then
        echo 123
    else
        return 1
    fi
}

run_applet() {
    if [ -n "${A5K_TEST_BUSYBOX:-}" ]; then
        "$A5K_TEST_BUSYBOX" "$@"
    else
        "$@"
    fi
}

busybox() {
    command_name=$1
    shift
    case "$command_name" in
        sleep)
            tick=$((tick+1))
            case "$scenario:$tick" in
                delayed:59|worker-timeout:1|changed-nonce:1|abort:1|stale-ready:1|false-ready:1|stale-phase:1)
                    echo '  [ui] start returned 0' >> "$EH" ;;
                engine-gone:1|osd-timeout:1|post-osd-timeout:1)
                    echo '  [ui] start returned 0' >> "$EH"
                    echo 'worker enter' > ctor_ran ;;
                false-phase:1)
                    echo '  [ui] start returned 0' >> "$EH"
                    echo 'worker enter extra' > ctor_ran ;;
                delayed:60)
                    echo 'worker enter' >> ctor_ran ;;
                delayed:240|post-osd-timeout:183)
                    echo 'past wait_osd_on' >> ctor_ran ;;
                quick:1)
                    echo '  [ui] start returned 0' >> "$EH"
                    echo "$ready_log" >> ui.log ;;
                delayed:290|changed-nonce:3)
                    echo "$ready_log" >> ui.log ;;
                false-admission:1)
                    echo '  [ui] start returned 0 suffix' >> "$EH"
                    echo "$ready_log" >> ui.log ;;
                false-ready:3)
                    echo '00:00:10.000 other process reports uicore UI running' > ui.log ;;
                abort:3)
                    echo 'inproc: app init FAILED' > ui.log ;;
                engine-gone:4) alive=no ;;
                changed-nonce:2) sim_nonce=1111111111111111 ;;
                refused-start:1) echo '  [ui] start returned 11' >> "$EH" ;;
            esac ;;
        cat)
            if [ "$1" = /proc/a5k_emunand ]; then
                printf 'state=UP sub=- nonce=%s opn=3 base=3 watch=0 usb=idle usb_seq=00000000 format=idle why=\n' "$sim_nonce"
            else
                run_applet cat "$@"
            fi ;;
        *) run_applet "$command_name" "$@" ;;
    esac
}

case "$scenario" in
    stale-admission)
        echo '  [ui] start returned 0' > "$EH" ;;
    stale-ready)
        echo "$ready_log" > ui.log ;;
    stale-phase)
        printf '%s\n' 'previous constructor' 'worker enter' > ctor_ran ;;
    delayed)
        echo "$ready_log" > ui.log
        printf '%s\n' 'previous constructor' 'worker enter' 'past wait_osd_on' > ctor_ran ;;
esac
"""


TEST_BUSYBOX = os.environ.get("A5K_TEST_BUSYBOX")
SHELL = [TEST_BUSYBOX, "sh"] if TEST_BUSYBOX else ["sh"]


class ReplacementUiTests(unittest.TestCase):
    def run_case(self, scenario):
        with tempfile.TemporaryDirectory() as directory:
            engine = Path(directory) / "engine_host"
            engine.write_text("#!/bin/sh\nexit 0\n")
            engine.chmod(0o755)
            script = "\n".join((GUEST, HELPERS, LOG_START, "wait", UI_STAGE))
            result = subprocess.run([*SHELL, "-uc", script, "test", scenario],
                                    cwd=directory, capture_output=True, text=True, timeout=60)
            if scenario in ("stale-phase", "delayed"):
                self.assertTrue((Path(directory) / "ctor_ran").read_text().startswith("previous constructor\n"))
            if scenario in ("stale-ready", "delayed"):
                log = (Path(directory) / "ui.log").read_text()
                self.assertTrue(log.startswith("00:00:10.000 inproc: uicore UI running"))
            return result

    def test_observed_osd_wait_and_setup_each_have_time_after_late_admission(self):
        result = self.run_case("delayed")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("RUNNING:", result.stdout)
        self.assertIn("at tick 290", result.stdout)

    def test_quick_worker_starts_without_waiting_out_its_deadline(self):
        result = self.run_case("quick")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("RUNNING:", result.stdout)
        self.assertIn("at tick 1", result.stdout)

    def test_stale_logs_cannot_supply_either_marker(self):
        for scenario, message in (("stale-admission", "native shooting did not admit the UI"),
                                  ("stale-ready", "UI worker did not become ready")):
            with self.subTest(scenario=scenario):
                result = self.run_case(scenario)
                self.assertEqual(result.returncode, 1)
                self.assertIn(message, result.stdout)
                self.assertNotIn("RUNNING:", result.stdout)

    def test_playback_cannot_consume_the_worker_deadline(self):
        result = self.run_case("no-start")
        self.assertEqual(result.returncode, 1)
        self.assertIn("native shooting did not admit the UI", result.stdout)
        self.assertIn("at tick 60", result.stdout)

    def test_lookalike_log_lines_fail_their_respective_checks(self):
        for scenario, message in (("false-admission", "native shooting did not admit the UI"),
                                  ("false-ready", "UI worker did not become ready")):
            with self.subTest(scenario=scenario):
                result = self.run_case(scenario)
                self.assertEqual(result.returncode, 1)
                self.assertIn(message, result.stdout)
                self.assertNotIn("RUNNING:", result.stdout)

    def test_worker_start_does_not_count_as_ready(self):
        result = self.run_case("worker-timeout")
        self.assertEqual(result.returncode, 1)
        self.assertIn("UI worker did not become ready", result.stdout)
        self.assertIn("at tick 61", result.stdout)

    def test_stale_or_lookalike_constructor_does_not_extend_setup(self):
        for scenario in ("stale-phase", "false-phase"):
            with self.subTest(scenario=scenario):
                result = self.run_case(scenario)
                self.assertEqual(result.returncode, 1)
                self.assertIn("UI worker did not become ready", result.stdout)
                self.assertIn("at tick 61", result.stdout)

    def test_confirmed_osd_wait_is_bounded(self):
        result = self.run_case("osd-timeout")
        self.assertEqual(result.returncode, 1)
        self.assertIn("UI worker panel wait did not finish", result.stdout)
        self.assertIn("at tick 211", result.stdout)

    def test_silent_setup_after_osd_has_the_short_bound(self):
        result = self.run_case("post-osd-timeout")
        self.assertEqual(result.returncode, 1)
        self.assertIn("UI worker did not become ready", result.stdout)
        self.assertIn("at tick 243", result.stdout)

    def test_engine_exit_cannot_be_reported_as_ready(self):
        result = self.run_case("engine-gone")
        self.assertEqual(result.returncode, 1)
        self.assertIn("engine_host exited", result.stdout)
        self.assertNotIn("RUNNING:", result.stdout)

    def test_replaced_guard_cannot_be_reported_as_ready(self):
        result = self.run_case("changed-nonce")
        self.assertEqual(result.returncode, 1)
        self.assertIn("guard state:", result.stdout)
        self.assertNotIn("RUNNING:", result.stdout)

    def test_worker_abort_and_start_refusal_fail_promptly(self):
        for scenario, message, tick in (("abort", "UI worker aborted", 3),
                                        ("refused-start", "UI worker could not start", 1)):
            with self.subTest(scenario=scenario):
                result = self.run_case(scenario)
                self.assertEqual(result.returncode, 1)
                self.assertIn(message, result.stdout)
                self.assertIn(f"at tick {tick}", result.stdout)


if __name__ == "__main__":
    unittest.main()
