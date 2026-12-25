"""Standalone sampler checks. Run with python3 -I test_gallery_response.py."""

import csv
from pathlib import Path
import shlex
import socketserver
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from gallery_response import Frame, Operation, Sample, analyze, collect, main, read_ppm
from gallery_response import screenshot


def frame(count=0, transient=False, black=False):
    rgb = bytearray((0 if black else 32,) * (204 * 3))
    for pixel in range(count):
        rgb[3 * pixel + 1] = 58
    if transient:
        rgb[-1] = 19
    return Frame((204, 1), bytes(rgb))


def samples(*items):
    return [Sample(ms - 2, ms, f) for ms, f in items]


class AnalysisTests(unittest.TestCase):
    def test_first_crossings_and_repeated_glitch(self):
        before = frame()
        final = frame(200)
        result, trace = analyze(
            before,
            samples((10, before), (35, frame(transient=True)), (55, frame(4)),
                    (75, frame(100)), (95, frame(190)), (115, frame(199)),
                    (138, frame(180)), (160, frame(199)), (181, final),
                    (205, final), (230, final), (255, final)),
            settle_ms=70, hold_ms=100,
        )
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["changed_px"], 200)
        self.assertEqual(result["first_visual_ms"], 35)
        for metric, first, settled in [
            ("t2_ms", 55, 55), ("t50_ms", 75, 75), ("t95_ms", 95, 160),
            ("t99_5_ms", 115, 160),
        ]:
            self.assertEqual(result[metric], first)
            self.assertEqual(result["settled_" + metric], settled)
        self.assertEqual(result["stable_samples"], 4)
        self.assertEqual(result["stable_tail_ms"], 74)
        self.assertEqual(result["cadence_median_ms"], 22)
        self.assertEqual(result["cadence_max_ms"], 25)
        self.assertEqual(trace[1][2:], (1, 201, 0.0))

    def test_invalid_endpoints(self):
        before, final, black = frame(), frame(100), frame(black=True)
        stable = samples((100, final), (190, final), (290, final))
        cases = [
            (black, stable, 0, "black_baseline"),
            (before, samples((100, black), (200, black), (300, black)),
             0, "black_endpoint"),
            (before, samples((50, final), (100, before), (200, before), (300, before)),
             0, "unchanged"),
            (before, samples((100, before), (190, before), (290, final)),
             0, "unsettled"),
            (before, stable, 215, "unsettled"),
            (before, [], 0, "timeout"),
        ]
        for baseline, captures, hold, status in cases:
            with self.subTest(status=status, hold=hold):
                result, _ = analyze(baseline, captures, 100, hold)
                self.assertEqual(result["status"], status)
                self.assertIsNone(result["t95_ms"])
                self.assertIsNone(result["settled_t95_ms"])

    def test_rgb_tolerance_and_qemu_ppm_validation(self):
        with tempfile.TemporaryDirectory() as temp:
            ppm = Path(temp) / "capture.ppm"
            ppm.write_bytes(b"P6\n2 1\n255\n" + bytes([32] * 6) + b"\0\0")
            before = read_ppm(ppm)
            self.assertEqual(before.rgb, bytes([32] * 6))
            ppm.write_bytes(b"P6\n2 1\n255\n\0")
            with self.assertRaises(ValueError):
                read_ppm(ppm)

        final = Frame((2, 1), bytes((44, 32, 32, 32, 19, 32)))
        result, _ = analyze(before, samples((100, final), (200, final), (300, final)),
                            settle_ms=100, hold_ms=0)
        self.assertEqual(result["changed_px"], 1)
        self.assertEqual(result["t99_5_ms"], 100)

    def test_missing_dump_never_reuses_prior_frame(self):
        with tempfile.TemporaryDirectory() as temp:
            ppm = Path(temp) / "capture.ppm"
            ppm.write_bytes(b"stale")
            with self.assertRaises(FileNotFoundError):
                screenshot(Mock(), ppm)
            self.assertFalse(ppm.exists())

    def test_retained_frame_limit(self):
        before, after = frame(), frame(100)
        operation = Operation("long", "play", 1, 300, 0.045)
        with (patch("gallery_response.screenshot", side_effect=[before, after]),
              patch("gallery_response.MAX_CAPTURE_BYTES", len(before.rgb))):
            baseline, captures, _, status, error = collect(Mock(), None, operation)
        self.assertEqual(baseline, before)
        self.assertEqual(captures, [])
        self.assertEqual(status, "capture_error")
        self.assertIn("capture limit reached", error)


class SimulatedMonitor(socketserver.StreamRequestHandler):
    def handle(self):
        self.wfile.write(b"QEMU monitor\r\n(qemu) ")
        current = self.server.states[0]
        for line in self.rfile:
            command, *args = shlex.split(line.decode())
            if command == "sendkey":
                self.server.keys.append(args)
                current = self.server.states[len(self.server.keys)]
            elif command == "screendump":
                self.server.capture_path = Path(args[0])
                self.server.capture_path.write_bytes(b"P6\n204 1\n255\n" + current.rgb)
            self.wfile.write(line + b"(qemu) ")


class CliTests(unittest.TestCase):
    def test_local_monitor_sequence_and_private_capture_cleanup(self):
        class LocalServer(socketserver.ThreadingTCPServer):
            daemon_threads = True

        with tempfile.TemporaryDirectory() as temp, LocalServer(
                ("127.0.0.1", 0), SimulatedMonitor) as server:
            server.states = [frame(), frame(100), frame(200)]
            server.keys = []
            thread = threading.Thread(target=server.serve_forever,
                                      kwargs={"poll_interval": 0.02})
            thread.start()
            try:
                out = Path(temp) / "samples"
                code = main(["--mon", str(server.server_address[1]), "--out", str(out),
                             "--settle-ms", "80", "enter:play:.5:20:.025",
                             "back:ok:.5:20:.025"])
            finally:
                server.shutdown()
                thread.join()
            self.assertEqual(server.keys, [["p", "20"], ["ret", "20"]])
            self.assertEqual(code, 0)
            self.assertFalse(server.capture_path.exists())
            with (out / "summary.tsv").open() as file:
                rows = list(csv.DictReader(file, delimiter="\t"))
            self.assertEqual([r["status"] for r in rows], ["ok", "ok"])
            self.assertEqual([r["changed_px"] for r in rows], ["100", "100"])
            self.assertTrue(all(float(r["cadence_median_ms"]) > 0 for r in rows))
            self.assertEqual((out / "enter.final.png").read_bytes(),
                             (out / "back.before.png").read_bytes())
            self.assertTrue((out / "back.tsv").exists())


if __name__ == "__main__":
    unittest.main()
