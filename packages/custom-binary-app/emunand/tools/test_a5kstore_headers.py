"""Check that first enrollment is reserved for an empty overlay header area."""

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


class OverlayHeaderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.directory = Path(temporary.name)
        cls.program = cls.directory / 'a5kstore'
        source = Path(__file__).with_name('a5kstore.c')
        subprocess.run(['cc', '-O2', str(source), '-o', str(cls.program)], check=True)

    def test_enrollment_decision(self):
        lba = 2
        partition_start = 12800
        sectors = 26624
        valid = bytearray(4096)
        struct.pack_into('<12sIII', valid, 0, b'A5KLOVL01', lba, partition_start, sectors)
        bad_magic = bytearray(valid)
        bad_magic[0] ^= 1
        nonempty_tail = bytearray(4096)
        nonempty_tail[512] = 1
        partial_enrollment = b'\0' * 4096 + b'\xeb' + b'\0' * 509 + b'\x55\xaa'
        for label, payload, status, receipt in (
            ('uninitialized', bytes(4096), 3, 'hdr=absent'),
            ('interrupted first copy', partial_enrollment, 3, 'hdr=absent'),
            ('wrong magic', bad_magic, 1, 'hdr=mismatch'),
            ('nonempty reserved sector', nonempty_tail, 1, 'hdr=mismatch'),
            ('short header area', bytes(512), 1, 'cannot read overlay header area'),
            ('enrolled', valid, 0, 'hdr=ok'),
        ):
            with self.subTest(label=label):
                image = self.directory / 'card.img'
                image.write_bytes(bytes(lba * 512) + payload)
                result = subprocess.run(
                    [self.program, 'vhdr', image, str(lba), 'lovl', str(partition_start), str(sectors)],
                    capture_output=True, text=True,
                )
                self.assertEqual(result.returncode, status, result.stderr)
                self.assertIn(receipt, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
