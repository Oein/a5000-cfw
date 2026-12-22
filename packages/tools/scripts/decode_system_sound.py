#!/usr/bin/env python3
"""Decode a5000 packed system-sound resources (PIN/APP beeps) to 16-bit PCM.

The resources are a headerless stream of 32-byte records. Byte 0 of a record is
a control byte: bits 3:0 are a left shift (0-8 observed) and bit 4 selects a
first-order predictor (prev * 60/64). Bytes 1-31 are signed 8-bit residuals.
Predictor history continues across records. One mono stream is produced.
See docs/RE/emulator/RE_AUDIO.md (packed encoding section) for the evidence and
for the parts that remain hypotheses (rounding, rate, post-decoder chain).

This script holds no Sony data. Point it at an extracted avsystemsound
directory or at captured guest spans; keep generated audio in private paths.
"""

import argparse
import json
import math
from pathlib import Path
import statistics
import struct
import sys
import wave

RECORD = 32
KA, SHA, KASHA = ("Dslr_Emnt_Shutter_Ka.bin", "Dslr_Emnt_Shutter_Sha.bin",
                  "Dslr_Emnt_10FPS_Kasha.bin")


def decode(data, coef=60, rounding="round", stereo=False):
    """Return the decoded samples as a list of ints."""
    if not data or len(data) % RECORD:
        raise ValueError("expected a nonempty multiple of 32 bytes")
    out, prev, index = [], [0, 0], 0
    for offset in range(0, len(data), RECORD):
        control = data[offset]
        if control >> 5 or (control & 0x0F) > 8:
            raise ValueError(f"unexpected control byte {control:#04x} at {offset}")
        shift, predict = control & 0x0F, control & 0x10
        for residual in struct.unpack_from("31b", data, offset + 1):
            channel = index & 1 if stereo else 0
            sample = residual << shift
            if predict:
                product = prev[channel] * coef
                if rounding == "round":
                    sample += (product + 32) >> 6
                elif rounding == "floor":
                    sample += product >> 6
                else:
                    sample += int(product / 64)
            prev[channel] = sample
            out.append(sample)
            index += 1
    return out


def aligned(a, b, shift):
    n = min(len(a), len(b) - shift)
    return a[:n], b[shift:shift + n]


def pair_stats(a, b, shift):
    left, right = aligned(a, b, shift)
    rms = math.sqrt(math.fsum((x - y) ** 2 for x, y in zip(left, right)) / len(left))
    return {"shift": shift, "values": len(left),
            "correlation": round(statistics.correlation(left, right), 7),
            "rms_difference": round(rms, 3)}


def validate(asset_dir, rate):
    files = {p.name: p.read_bytes() for p in sorted(asset_dir.glob("*.bin"))}
    if not {KA, SHA, KASHA} <= files.keys():
        raise ValueError("directory must contain the stock KA, SHA and KASHA resources")
    report = {"assets": {}, "sha_pair": {}, "shift_economy": {}}
    for name, data in files.items():
        pcm = decode(data)
        report["assets"][name] = {
            "bytes": len(data), "records": len(data) // RECORD, "samples": len(pcm),
            "ms_at_rate": round(1000 * len(pcm) / rate, 1),
            "min": min(pcm), "max": max(pcm),
            "clips_s16": any(v > 32767 or v < -32768 for v in pcm)}
    ka, sha, kasha = files[KA], files[SHA], files[KASHA]
    if not kasha.startswith(ka):
        raise ValueError("KASHA does not start with KA")
    suffix = kasha[len(ka):]
    reference = decode(sha)
    shift = max(range(0, 43), key=lambda s: statistics.correlation(
        *aligned(reference, decode(suffix), s)))
    for coef in (56, 58, 60, 62, 64):
        for rounding in ("round", "floor", "trunc"):
            report["sha_pair"][f"{coef}/64 {rounding}"] = pair_stats(
                decode(sha, coef, rounding), decode(suffix, coef, rounding), shift)
    report["sha_pair"]["60/64 interleaved-stereo"] = max(
        (pair_stats(decode(sha, stereo=True), decode(suffix, stereo=True), s)
         for s in range(0, 43)), key=lambda r: r["correlation"])
    for data in set(files.values()):
        for offset in range(0, len(data), RECORD):
            s = data[offset] & 0x0F
            if s:
                peak = max(abs(v) for v in struct.unpack_from("31b", data, offset + 1))
                bucket = report["shift_economy"].setdefault(str(s), [0, 0])
                bucket[0] += 1
                bucket[1] += peak >= 64
    return report


def write_wav(path, pcm, rate):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(struct.pack(f"<{len(pcm)}h", *pcm))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+", type=Path,
                    help="asset directory (with --validate) or resource/span files")
    ap.add_argument("--validate", action="store_true",
                    help="print structural and SHA-pair checks as JSON")
    ap.add_argument("--rate", type=int, default=12000,
                    help="sample rate used for durations and WAV headers (default 12000)")
    ap.add_argument("--wav-dir", type=Path, help="write mono S16LE WAVs here (private path)")
    ap.add_argument("--same-as", type=Path,
                    help="compare each input's bytes and decoded PCM with this resource")
    args = ap.parse_args()
    try:
        if args.validate:
            print(json.dumps(validate(args.inputs[0], args.rate), indent=1))
            return
        reference = decode(args.same_as.read_bytes()) if args.same_as else None
        for path in args.inputs:
            data = path.read_bytes()
            pcm = decode(data)
            line = {"file": path.name, "samples": len(pcm),
                    "ms_at_rate": round(1000 * len(pcm) / args.rate, 1)}
            if reference is not None:
                line["bytes_equal"] = data == args.same_as.read_bytes()
                line["pcm_equal"] = pcm == reference
            if args.wav_dir:
                args.wav_dir.mkdir(parents=True, exist_ok=True)
                write_wav(args.wav_dir / (path.stem + ".wav"), pcm, args.rate)
            print(json.dumps(line))
    except (OSError, ValueError, statistics.StatisticsError) as error:
        sys.exit(f"{ap.prog}: {error}")


if __name__ == "__main__":
    main()
