#!/usr/bin/env python3
"""Generate a synthetic UIFA and exercise the compact bundle's host tooling."""
import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parent
NATIVE = TOOLS.parent.parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


generator = load("compact_fonts", TOOLS / "compact_fonts.py")
assembly = load("assets_payload", NATIVE / "emunand/launcher/assets_payload.py")
FONT = "font_ui_15.bin"


def synthetic_font():
    entries = [
        (32, 8, 8, 0, 0, 0, 0, 64, 0),
        (65, 1, 1, 3, 2, -1, 2, 192, 0),
        (66, 5, 1, 2, 3, 0, 3, 128, 0),
        (67, 3, 5, 4, 2, 1, 2, 256, 0),
    ]
    table = b"".join(generator.GLYPH.pack(*entry) for entry in entries)
    pixels = bytes(range(64))
    header = generator.HEADER.pack(b"UIFA", 1, 15, 8, 8, 12, 3, 15, 192, len(entries),
                                   generator.HEADER.size, generator.HEADER.size + len(table),
                                   generator.checksum(table))
    return header + table + pixels


def view(font_data):
    hdr = generator.HEADER.unpack_from(font_data)
    count, table_offset, pixel_offset, checksum = hdr[-4:]
    table = font_data[table_offset:table_offset + count * generator.GLYPH.size]
    rows = {}
    for cp, x, y, w, h, left, top, advance, reserved in generator.GLYPH.iter_unpack(table):
        assert x + w <= hdr[3] and y + h <= hdr[4]
        base = pixel_offset + y * hdr[3] + x
        mask = b"".join(font_data[base + row * hdr[3]:base + row * hdr[3] + w]
                        for row in range(h))
        rows[cp] = (w, h, left, top, advance, reserved, mask)
    return hdr[:4] + hdr[5:-1], checksum, rows


class FontPackTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="a5k-font-pack-test-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.raw = synthetic_font()
        self.legacy = self.root / "legacy"
        self.legacy.mkdir()
        (self.legacy / FONT).write_bytes(self.raw)
        (self.legacy / "icons.bin").write_bytes(b"unchanged icons")
        self.catalog = self.root / "fonts.h"
        _, check, _ = view(self.raw)
        self.catalog.write_text(f'    {{ "{FONT}", FACE_UI, 15, 12, 3, 15, 8, 8, 4, 0x{check:08x}u }},\n')

    def stage(self, name):
        output = self.root / name
        header = self.root / (name + ".h")
        run = subprocess.run([sys.executable, "-I", str(TOOLS / "compact_fonts.py"),
                              "--source", str(self.legacy), "--catalog", str(self.catalog),
                              "--out", str(output), "--checksums", str(header)],
                             capture_output=True, text=True)
        return output, header, run

    def test_generation_preserves_metrics_masks_and_reproduces(self):
        packed, legacy_checksum, packed_checksum, _ = generator.compact(self.raw)
        old_metadata, old_check, original = view(self.raw)
        new_metadata, new_check, new_glyphs = view(packed)
        self.assertEqual((old_metadata, original), (new_metadata, new_glyphs))
        self.assertEqual((old_check, new_check), (legacy_checksum, packed_checksum))
        self.assertNotEqual(old_check, new_check)
        self.assertLess(len(packed), len(self.raw))
        first, first_header, run = self.stage("first")
        self.assertEqual(run.returncode, 0, run.stderr)
        second, second_header, run = self.stage("second")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(first_header.read_bytes(), second_header.read_bytes())
        self.assertIn(f"0x{old_check:08x}u ? 0x{new_check:08x}u", first_header.read_text())
        for file in first.iterdir():
            self.assertEqual(file.read_bytes(), (second / file.name).read_bytes())
        self.assertEqual(packed, (first / "font_ui_15.uifa").read_bytes())

    def test_rejects_bad_font_and_wrong_catalog_before_output(self):
        bad_header = bytearray(self.raw)
        struct.pack_into("<I", bad_header, 24, 0xFFFFFFFF)
        for bad in (self.raw[:35], bytes(bad_header), self.raw[:-1]):
            with self.assertRaises(ValueError):
                generator.compact(bad)
        wrong = bytearray(self.raw)
        wrong[generator.HEADER.size] ^= 1
        with self.assertRaisesRegex(ValueError, "checksum"):
            generator.compact(wrong)
        self.catalog.write_text(self.catalog.read_text().replace("0x", "0xe"))
        output, header, run = self.stage("wrong-catalog")
        self.assertNotEqual(run.returncode, 0)
        self.assertFalse(output.exists())
        self.assertFalse(header.exists())

    def test_legacy_and_packed_pairing(self):
        folder, header, run = self.stage("bundle")
        self.assertEqual(run.returncode, 0, run.stderr)
        mark = json.loads((folder / "packed-fonts.json").read_text())
        pack_id, catalog_id = mark["pack_id"], mark["catalog_id"]
        compatible = f"a5k-uifa1-pack:{catalog_id}:{pack_id}\0".encode("ascii")
        inexact = f"a5k-uifa1-pack:{'0' * 64}:{pack_id}\0".encode("ascii")
        self.assertIn("UICORE_UIFA_CATALOG_ID", header.read_text())
        self.assertIn(pack_id, header.read_text())
        self.assertEqual(list(assembly.read_assets(self.legacy, b"original UI")),
                         [("FUI15.BIN", self.raw, 0), ("ICONS.BIN", b"unchanged icons", 0x18)])
        self.assertEqual(assembly.read_assets(folder, compatible),
                         [("FUI15.BIN", (folder / "font_ui_15.uifa").read_bytes(), 0),
                          ("ICONS.BIN", b"unchanged icons", 0x18)])
        for bad in (b"original UI", inexact):
            with self.assertRaisesRegex(ValueError, "selected UI"):
                assembly.read_assets(folder, bad)
        changed = folder / "font_ui_15.uifa"
        damaged = changed.read_bytes()[:-1]
        changed.write_bytes(damaged)
        with self.assertRaisesRegex(ValueError, "payload checksum"):
            assembly.read_assets(folder, compatible)
        mark["assets"][changed.name] = hashlib.sha256(damaged).hexdigest()
        (folder / "packed-fonts.json").write_text(json.dumps(mark))
        with self.assertRaisesRegex(ValueError, "does not match its ID"):
            assembly.read_assets(folder, compatible)
        (folder / "packed-fonts.json").unlink()
        with self.assertRaisesRegex(ValueError, "require.*manifest"):
            assembly.read_assets(folder, compatible)

    def test_legacy_case_flags_follow_the_original_filename(self):
        (self.legacy / "icons_.bin").write_bytes(b"legacy extra alias")
        entries = list(assembly.read_assets(self.legacy, b"original UI"))
        self.assertEqual(entries, [("FUI15.BIN", self.raw, 0),
                                   ("ICONS.BIN", b"unchanged icons", 0x18),
                                   ("ICONS.BIN", b"legacy extra alias", 0)])


if __name__ == "__main__":
    unittest.main()
