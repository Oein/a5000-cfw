#!/usr/bin/env python3
"""Compare the archived Sony system-sound resources without emitting audio."""

import argparse
import json
import math
from pathlib import Path
import statistics
import struct

RECORD_BYTES = 32
CONTROL_VALUES = set(range(9)) | set(range(16, 25))
KA = "Dslr_Emnt_Shutter_Ka.bin"
SHA = "Dslr_Emnt_Shutter_Sha.bin"
KASHA = "Dslr_Emnt_10FPS_Kasha.bin"


def reconstruct(data: bytes, feedback: float) -> list[float]:
    result = []
    previous = 0.0
    for offset in range(0, len(data), RECORD_BYTES):
        control = data[offset]
        scale = 1 << (control & 0x0F)
        coefficient = feedback if control & 0x10 else 0.0
        for residual in struct.unpack_from("31b", data, offset + 1):
            previous = coefficient * previous + scale * residual
            result.append(previous)
    return result


def align(
    reference: list[float], candidate: list[float], shift: int
) -> tuple[list[float], list[float]]:
    start = max(0, -shift)
    stop = min(len(reference), len(candidate) - shift)
    return reference[start:stop], candidate[start + shift:stop + shift]


def inspect_assets(asset_dir: Path) -> dict:
    files = {path.name: path.read_bytes() for path in sorted(asset_dir.glob("*.bin"))}
    if not {KA, SHA, KASHA} <= files.keys():
        raise ValueError("the directory must contain the stock KA, SHA and KASHA files")
    for name, data in files.items():
        if not data or len(data) % RECORD_BYTES:
            raise ValueError(f"{name}: expected nonempty 32-byte records")
        if not set(data[::RECORD_BYTES]) <= CONTROL_VALUES:
            raise ValueError(f"{name}: unexpected control byte")

    ka = files[KA]
    sha = files[SHA]
    kasha = files[KASHA]
    if not kasha.startswith(ka):
        raise ValueError("KASHA does not start with the full KA resource")
    suffix = kasha[len(ka):]
    if len(suffix) != len(sha) or len(sha) < 2 * RECORD_BYTES:
        raise ValueError("the SHA resources must have matching nontrivial lengths")

    reference = reconstruct(sha, 0)
    candidate = reconstruct(suffix, 0)
    try:
        correlation, shift = max(
            (statistics.correlation(*align(reference, candidate, offset)), offset)
            for offset in range(-42, 43)
        )
        left, right = align(reconstruct(sha, 15 / 16), reconstruct(suffix, 15 / 16), shift)
        feedback_correlation = statistics.correlation(left, right)
    except statistics.StatisticsError as error:
        raise ValueError("the SHA resources do not contain a measurable signal") from error

    return {
        "assets": len(files),
        "distinct_assets": len(set(files.values())),
        "records": sum(len(data) for data in files.values()) // RECORD_BYTES,
        "control_values": sorted({value for data in files.values() for value in data[::RECORD_BYTES]}),
        "ka_prefix_bytes": len(ka),
        "sha_suffix_bytes": len(suffix),
        "sha_suffix_different_bytes": sum(left != right for left, right in zip(sha, suffix)),
        "best_shift_payload_values": shift,
        "scaled_residual_correlation": correlation,
        "conditional_feedback": "15/16",
        "feedback_correlation": feedback_correlation,
        "feedback_rms_difference": math.sqrt(
            math.fsum((a - b) ** 2 for a, b in zip(left, right)) / len(left)
        ),
        "aligned_values": len(left),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("asset_dir", type=Path, help="directory containing stock .bin sound resources")
    arguments = parser.parse_args()
    try:
        result = inspect_assets(arguments.asset_dir)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
