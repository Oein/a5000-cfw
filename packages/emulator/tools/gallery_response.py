#!/usr/bin/env python3
r"""Measure emulator panel response to sequential physical controls over local HMP.

Requires NumPy and Pillow. Run against an already booted VM in a known state,
with matched guest settings, media, host load and sampling options for both runs.

  python3 -I packages/emulator/tools/gallery_response.py --mon 55780 \
      --out run-results enter:play:12 next:right:5:300:0.045

Each operation is NAME:KEY:SECONDS[:HOLD_MS[:SAMPLE_SECONDS]]. KEY follows
a5kkey.py list, or '-' for an idle probe. The output directory must be new.
The summary and per-step TSVs use host monotonic time from dispatching sendkey
(or starting an idle probe) to screenshot completion. The first visual change
is the first pixel with any RGB channel more than 12 levels from the baseline.
Progress is the fraction of baseline-to-final changed pixels whose RGB
channels are all within 12 levels of the final screenshot. t2, t50, t95 and
t99_5 are first crossings. settled_t* are crossings sustained through the final
sample. The nominal sampling period is a target, with actual cadence in the TSV.

The final tail must contain at least three post-hold captures within 12 levels
of the final frame at every RGB channel. A keyed step needs a nonblack baseline
and endpoint and at least one changed pixel. A failed keyed step makes the
command exit nonzero. A capture error stops the sequence. Each step retains
at most 128 MiB of RGB data and 20,000 samples. Shorten the duration or increase
the sample period if a step reaches either limit.

Verify each before/final PNG shows the expected state, including the selected
item, zoom, and complete content. A visually stable screen can be the wrong
endpoint. Results and PNGs may contain private media and belong in local storage.
"""

import argparse
import csv
import math
from pathlib import Path
import re
import socket
import statistics
import sys
import tempfile
import time
from dataclasses import dataclass

# Isolated Python mode omits the script directory from sys.path.
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from a5kkey import CONTROLS, Mon

import numpy as np
from PIL import Image


RGB_TOLERANCE = 12
MAX_FRAME_BYTES = 8 * 1024**2
MAX_CAPTURE_BYTES = 128 * 1024**2
MAX_SAMPLES = 20_000
THRESHOLDS = {"t2_ms": 0.02, "t50_ms": 0.5, "t95_ms": 0.95, "t99_5_ms": 0.995}


@dataclass(frozen=True)
class Operation:
    name: str
    key: str
    seconds: float
    hold_ms: int
    period_s: float


@dataclass(frozen=True)
class Frame:
    size: tuple[int, int]
    rgb: bytes

    def pixels(self):
        return np.frombuffer(self.rgb, dtype=np.uint8).reshape(-1, 3)

    def save(self, path):
        Image.frombytes("RGB", self.size, self.rgb).save(path, compress_level=1)


@dataclass(frozen=True)
class Sample:
    request_ms: float
    elapsed_ms: float
    frame: Frame


class PanelMonitor(Mon):
    def read(self, timeout):
        reply = super().read(timeout)
        if not reply.endswith("(qemu) "):
            raise TimeoutError("HMP prompt missing (timeout or disconnect)")
        return reply

    def checked_command(self, command):
        reply = self.cmd(command)
        if reply:
            raise RuntimeError(reply)


def read_ppm(path):
    # HMP screendump writes this fixed, binary PPM header.
    with path.open("rb") as stream:
        magic = stream.readline(64)
        size = tuple(map(int, stream.readline(64).split()))
        maxval = stream.readline(64)
        if magic != b"P6\n" or maxval != b"255\n" or len(size) != 2 or min(size) < 1:
            raise ValueError("invalid QEMU screendump header")
        width, height = size
        row_bytes = width * 3
        stride = (row_bytes + 3) & ~3
        expected = stride * height
        if expected > MAX_FRAME_BYTES:
            raise ValueError("QEMU screendump exceeds the frame size limit")
        rgb = stream.read(expected + 1)
    if len(rgb) == expected and stride != row_bytes:
        rgb = b"".join(rgb[i:i + row_bytes] for i in range(0, len(rgb), stride))
    if len(rgb) != row_bytes * height:
        raise ValueError("truncated or invalid QEMU screendump")
    return Frame(size, rgb)


def screenshot(monitor, path):
    # Remove the prior capture so a monitor error cannot yield a stale frame.
    path.unlink(missing_ok=True)
    quoted = str(path).replace("\\", "\\\\").replace('"', '\\"')
    quoted = quoted.replace("\n", "\\n").replace("\r", "\\r")
    monitor.checked_command(f'screendump "{quoted}"')
    return read_ppm(path)


def collect(monitor, ppm, operation):
    before = None
    samples = []
    sendkey_ms = None
    try:
        before = screenshot(monitor, ppm)
        retained_bytes = len(before.rgb)
        previous = before
        start = time.monotonic()
        if operation.key != "-":
            monitor.checked_command(
                f"sendkey {CONTROLS[operation.key][0]} {operation.hold_ms}"
            )
            sendkey_ms = (time.monotonic() - start) * 1000

        request = time.monotonic()
        while request - start < operation.seconds:
            frame = screenshot(monitor, ppm)
            elapsed_ms = (time.monotonic() - start) * 1000
            if frame.size != before.size:
                raise ValueError("panel dimensions changed during capture")
            if frame == previous:
                frame = previous
            else:
                retained_bytes += len(frame.rgb)
            if retained_bytes > MAX_CAPTURE_BYTES or len(samples) >= MAX_SAMPLES:
                raise RuntimeError("capture limit reached; shorten the step or sample less often")
            samples.append(Sample((request - start) * 1000, elapsed_ms, frame))
            previous = frame
            delay = min(request + operation.period_s, start + operation.seconds)
            time.sleep(max(0, delay - time.monotonic()))
            request = time.monotonic()
    except TimeoutError as error:
        return before, samples, sendkey_ms, "timeout", str(error)
    except (OSError, ValueError, RuntimeError) as error:
        return before, samples, sendkey_ms, "capture_error", str(error)
    return before, samples, sendkey_ms, "", ""


def changed_pixels(reference, pixels):
    delta = np.abs(reference - pixels)
    return ((delta[:, 0] > RGB_TOLERANCE) | (delta[:, 1] > RGB_TOLERANCE)
            | (delta[:, 2] > RGB_TOLERANCE))


def crossings(times, progress):
    result = {}
    for name, threshold in THRESHOLDS.items():
        result[name] = next((t for t, p in zip(times, progress) if p >= threshold), None)
        settled = None
        for t, p in zip(reversed(times), reversed(progress)):
            if p < threshold:
                break
            settled = t
        result["settled_" + name] = settled
    return result


def analyze(before, samples, settle_ms, hold_ms, idle=False):
    summary = dict.fromkeys((
        "changed_px", "first_visual_ms", "stable_tail_ms", "stable_samples",
        "cadence_median_ms", "cadence_max_ms",
    ))
    summary.update(crossings([], []))
    summary["samples"] = len(samples)
    summary["status"] = "timeout"
    if not samples:
        return summary, []

    final = samples[-1].frame
    baseline = before.pixels().astype(np.int16)
    endpoint = final.pixels().astype(np.int16)
    mask = changed_pixels(baseline, endpoint)
    num_changed = np.count_nonzero(mask)
    summary["changed_px"] = num_changed
    rows = []
    progress = []
    times = []
    stable_start = 0
    prev = None
    for index, sample in enumerate(samples):
        if sample.frame is not prev:
            pixels = sample.frame.pixels()
            from_before = np.count_nonzero(changed_pixels(baseline, pixels))
            diff_final = changed_pixels(endpoint, pixels)
            from_final = np.count_nonzero(diff_final)
            fraction = ((num_changed - np.count_nonzero(diff_final & mask)) / num_changed
                        if num_changed else None)
            prev = sample.frame
        if from_before and summary["first_visual_ms"] is None:
            summary["first_visual_ms"] = sample.elapsed_ms
        if from_final:
            stable_start = index + 1
        rows.append((sample.request_ms, sample.elapsed_ms, from_before, from_final,
                     fraction))
        times.append(sample.elapsed_ms)
        progress.append(fraction)

    cadence = [b - a for a, b in zip(times, times[1:])]
    if cadence:
        summary["cadence_median_ms"] = statistics.median(cadence)
        summary["cadence_max_ms"] = max(cadence)
    tail_ms = max(0, times[-1] - max(times[stable_start], hold_ms))
    stable_samples = sum(t >= hold_ms for t in times[stable_start:])
    summary["stable_tail_ms"] = tail_ms
    summary["stable_samples"] = stable_samples
    if baseline.max() <= RGB_TOLERANCE:
        summary["status"] = "black_baseline"
    elif endpoint.max() <= RGB_TOLERANCE:
        summary["status"] = "black_endpoint"
    elif idle:
        summary["status"] = "idle"
    elif tail_ms < settle_ms or stable_samples < 3:
        summary["status"] = "unsettled"
    elif not num_changed:
        summary["status"] = "unchanged"
    else:
        summary["status"] = "ok"
        summary.update(crossings(times, progress))
    return summary, rows


def parse_operation(value):
    parts = value.split(":")
    try:
        name, key, seconds = parts[:3]
        hold_ms = int(parts[3]) if len(parts) > 3 else 300
        period_s = float(parts[4]) if len(parts) > 4 else 0.045
        seconds = float(seconds)
        if (len(parts) > 5 or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", name)
                or name.casefold() == "summary"
                or key not in {*CONTROLS, "-"} or not 0 < hold_ms <= 2**31 - 1
                or not all(math.isfinite(t) and t > 0 for t in (seconds, period_s))):
            raise ValueError
    except ValueError as error:
        raise argparse.ArgumentTypeError(
            "expected NAME:KEY:SECONDS[:HOLD_MS[:SAMPLE_SECONDS]] "
            "with positive times and a name other than 'summary'"
        ) from error
    return Operation(name, key, seconds, hold_ms, period_s)


def write_rows(path, headings, rows):
    with path.open("w", newline="") as file:
        writer = csv.writer(file, delimiter="\t", lineterminator="\n")
        writer.writerow(headings)
        for row in rows:
            writer.writerow(f"{v:.6f}" if isinstance(v, float) else v for v in row)


def run(args, monitor, ppm):
    results = []
    for operation in args.operations:
        before, samples, sendkey_ms, status, error = collect(monitor, ppm, operation)
        idle = operation.key == "-"
        hold_ms = 0 if idle else operation.hold_ms
        result, trace = analyze(before, samples, args.settle_ms, hold_ms, idle)
        if status:
            result.update(dict.fromkeys(crossings([], [])), status=status)
        result = dict(name=operation.name, key=operation.key, hold_ms=hold_ms,
                      duration_s=operation.seconds, target_period_ms=operation.period_s * 1000,
                      required_tail_ms=args.settle_ms, sendkey_ms=sendkey_ms,
                      **result, error=error)
        results.append(result)
        write_rows(args.out / "summary.tsv", result.keys(), (r.values() for r in results))
        write_rows(args.out / f"{operation.name}.tsv",
                   ("request_ms", "elapsed_ms", "changed_from_before_px",
                    "changed_from_final_px", "progress"), trace)
        if before is not None:
            before.save(args.out / f"{operation.name}.before.png")
        if samples:
            samples[-1].frame.save(args.out / f"{operation.name}.final.png")
        print(f"{operation.name} {result['status']}", flush=True)
        if error:
            print(f"{operation.name}: {error}", file=sys.stderr)
        if status:
            break
    return int(any(row["status"] not in {"ok", "idle"} for row in results))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--mon", type=int, required=True, help="local HMP TCP port")
    parser.add_argument("--out", type=Path, required=True, help="new output directory")
    parser.add_argument("--settle-ms", type=float, default=250,
                        help="minimum unchanged final tail, with at least three samples")
    parser.add_argument("operations", type=parse_operation, nargs="+", metavar="OPERATION")
    args = parser.parse_args(argv)
    if not (0 < args.mon < 65536):
        parser.error("--mon must be a port between 1 and 65535")
    if not math.isfinite(args.settle_ms) or args.settle_ms <= 0:
        parser.error("--settle-ms must be positive")
    if len({op.name.casefold() for op in args.operations}) != len(args.operations):
        parser.error("operation names must be unique")

    try:
        monitor = PanelMonitor(args.mon)
        with monitor.s as connection:
            connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            args.out.mkdir(parents=True, exist_ok=False)
            shared_memory = Path("/dev/shm")
            tmp = shared_memory if shared_memory.is_dir() else None
            with tempfile.TemporaryDirectory(prefix="a5k-panel-", dir=tmp) as scratch:
                return run(args, monitor, Path(scratch) / "capture.ppm")
    except (OSError, RuntimeError, ValueError) as error:
        print(f"gallery_response: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
