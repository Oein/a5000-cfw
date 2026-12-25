"""Host tests for a5kboot, the replacement card payload and the parsing in REPLACE.SH."""

import contextlib
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parent
LAUNCHER = TOOLS.parent / 'launcher'
START, COUNT = 12800, 26624
spec = importlib.util.spec_from_file_location('mkcard', LAUNCHER / 'mkcard.py')
mkcard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mkcard)


def backup(mode):
    subs, props = 0x108, 0x20
    data = 256 + subs * 6 + props * 6
    b = bytearray(data + 4)
    struct.pack_into('<III4sIIII', b, 0, 0x82ec0000, 0xaaaaaaaa, 1, b'BK4\0', subs, props, data, 4)
    struct.pack_into('<HI', b, 256 + 0x107 * 6, props, 0)
    struct.pack_into('<I', b, 256 + subs * 6 + 0x1f * 6 + 2, 1 << 24 | data)
    b[data] = mode
    struct.pack_into('<I', b, 32, sum(b))
    return bytes(b)


def settings(mode=3):
    """A 13 MiB FAT12 settings partition holding only BACKUP.BIN."""
    image = bytearray(COUNT * 512)
    struct.pack_into('<HBHBHHBH', image, 11, 512, 8, 1, 1, 512, COUNT, 0xf8, 10)
    image[54:62] = b'FAT12   '
    image[510:512] = b'\x55\xaa'
    body = backup(mode)
    image[512:515] = b'\xf8\xff\xff'
    image[512 + 3:512 + 5] = b'\xff\x0f'
    entry = 11 * 512
    image[entry:entry + 11] = b'BACKUP  BIN'
    image[entry + 11] = 0x20
    struct.pack_into('<HI', image, entry + 26, 2, len(body))
    image[43 * 512:43 * 512 + len(body)] = body
    return bytes(image)


class BootToolTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.dir = Path(temporary.name)
        cls.program = cls.dir / 'a5kboot'
        subprocess.run(['cc', '-O2', str(TOOLS / 'a5kboot.c'), '-o', str(cls.program), '-ldl'], check=True)
        cls.payload = {}
        for index, name in enumerate(('a5k_emunand.ko', 'a5k_bkreload.ko', 'a5kstore', 'a5kboot',
                                      'engine_host', 'ui.so', 'a5kinject', 'resync.so')):
            path = cls.dir / name if name != 'a5kboot' else cls.dir / 'boot-dummy'
            path.write_bytes(bytes((index + i) & 0xff for i in range(40000 + index)))
            cls.payload[name] = path
        cls.source = cls.dir / 'nand.img'
        cls.source.write_bytes(settings())

    def card(self, name, filesystem='fat32', gib=4, damage=(), replacement=True, **options):
        if filesystem == 'exfat' and not shutil.which('mkfs.exfat'):
            self.skipTest('mkfs.exfat not installed')
        out = self.dir / name
        files = [('REPLACE.SH', LAUNCHER / 'REPLACE.SH'), ('A5KBOOT', self.payload['a5kboot']),
                 ('ENGHOST', self.payload['engine_host'])] if replacement else None
        with open(os.devnull, 'w') as quiet:
            with contextlib.redirect_stdout(quiet):
                mkcard.build(str(out), gib, str(self.dir), str(LAUNCHER / 'LAUNCH.SH'), set(damage),
                             ui=str(self.payload['ui.so']), resync=str(self.payload['resync.so']),
                             inject=str(self.payload['a5kinject']), filesystem=filesystem,
                             replacement=files, **options)
        self.addCleanup(out.unlink, missing_ok=True)
        return out

    def run_tool(self, *arguments):
        return subprocess.run([self.program, *map(str, arguments)], capture_output=True, text=True)

    def resolve(self, card, name):
        result = self.run_tool('resolve', card, 'A5K/' + name)
        self.assertEqual(result.returncode, 0, result.stderr)
        return {k: v for k, v in (w.split('=') for w in result.stdout.split())}

    def usb_backup(self, card, nonce='0' * 16):
        store, image = self.resolve(card, 'EMUNAND.BIN'), self.resolve(card, 'SETTING.IMG')
        return self.run_tool('usb-backup', card, nonce, store['lba'], store['sectors'], image['lba'], image['sectors'])

    def digest(self, card):
        with card.open('rb') as file:
            result = hashlib.md5()
            for _ in range(640):
                result.update(file.read(1 << 20))
        return result.digest()

    def test_enroll_layouts(self):
        lbas = set()
        for label, filesystem, gib, filler in (
                ('fat32', 'fat32', 4, 0), ('fat32 with data', 'fat32', 16, 333),
                ('exfat 32', 'exfat', 32, 700), ('exfat 64', 'exfat', 64, 0),
                ('exfat 256, two-cluster bitmap', 'exfat', 256, 0)):
            with self.subTest(label):
                card = self.card('enroll.img', filesystem, gib, filler_mib=filler)
                self.assertNotEqual(self.usb_backup(card).returncode, 0)
                result = self.run_tool('enroll', card, 'A5K/SETTING.IMG', self.source)
                self.assertEqual(result.returncode, 0, result.stderr)
                lba = int(self.resolve(card, 'SETTING.IMG')['lba'])
                lbas.add(lba)
                self.assertEqual(self.run_tool('vhdr', card, lba, 'lovl', START, COUNT).returncode, 0)
                self.assertEqual(self.run_tool('vimg', card, lba + 8, self.source, COUNT).returncode, 0)
                result = self.usb_backup(card)
                self.assertEqual(result.stdout, 'usb_mode=03 nonce=' + '0' * 16 + '\n', result.stderr)
                self.assertEqual(self.run_tool('enroll', card, 'A5K/SETTING.IMG', self.source).returncode, 1)
                card.unlink()
        self.assertGreaterEqual(len(lbas), 2)

    def test_enroll_refusals(self):
        short = self.dir / 'short.img'
        short.write_bytes(bytes(4096))
        for label, damage, source in (('fragment', ('fragment',), self.source),
                                      ('truncated', ('truncate',), self.source),
                                      ('wrong source size', (), short)):
            with self.subTest(label):
                card = self.card('refuse.img', damage=damage)
                before = self.digest(card)
                self.assertEqual(self.run_tool('enroll', card, 'A5K/SETTING.IMG', source).returncode, 1)
                self.assertEqual(self.digest(card), before)
                card.unlink()

    def test_cat_and_log(self):
        for filesystem, gib in (('fat32', 4), ('exfat', 32)):
            with self.subTest(filesystem):
                card = self.card('cat.img', filesystem, gib)
                out = self.dir / 'out'
                sums = self.dir / 'sums'
                self.assertEqual(self.run_tool('cat', card, 'A5K/REPLACE.MD5', sums, 4096).returncode, 0)
                listed = dict(reversed(line.split('  ')) for line in sums.read_text().splitlines())
                self.assertEqual(set(listed), {'REPLACE.SH', 'A5KBOOT', 'ENGHOST', 'EMUNAND.KO', 'BKRELOAD.KO', 'A5KUI.SO'})
                for name, digest in listed.items():
                    self.assertEqual(self.run_tool('cat', card, 'A5K/' + name, out, 1 << 22).returncode, 0)
                    self.assertEqual(hashlib.md5(out.read_bytes()).hexdigest(), digest)
                    out.unlink()
                self.assertEqual(self.run_tool('cat', card, 'A5K/ENGHOST', out, 100).returncode, 1)
                self.assertEqual(self.run_tool('cat', card, 'A5K/MISSING', out, 100).returncode, 1)
                self.assertFalse(out.exists())
                log = self.dir / 'log'
                log.write_text('x' * 70000 + 'end')
                self.assertEqual(self.run_tool('logpad', log, self.dir / 'pad', 65536).returncode, 0)
                self.assertTrue((self.dir / 'pad').read_text().endswith('end'))
                self.assertEqual(self.run_tool('rawput', card, 'A5K/REPLACE.LOG', self.dir / 'pad').returncode, 0)
                self.assertEqual(self.run_tool('cat', card, 'A5K/REPLACE.LOG', out, 65536).returncode, 0)
                self.assertEqual(out.read_bytes(), (self.dir / 'pad').read_bytes())
                self.assertEqual(self.run_tool('rawput', card, 'A5K/ENGHOST', self.dir / 'pad').returncode, 64)
                sums.unlink(); out.unlink()
                card.unlink()

    def test_cat_fragmented(self):
        card = self.card('frag.img', damage=('fragment',))
        out = self.dir / 'frag'
        self.assertEqual(self.run_tool('cat', card, 'A5K/SETTING.IMG', out, 1 << 24).returncode, 0)
        self.assertEqual(out.stat().st_size, mkcard.LOVL_SECT * 512)

    def test_usb_source(self):
        for mode in (1, 2, 3, 4):
            self.source.with_name('mode').write_bytes(settings(mode))
            result = self.run_tool('usb-source', self.dir / 'mode')
            self.assertEqual((result.returncode, result.stdout), (0, 'usb_mode=%02d\n' % mode))
        damaged = bytearray(settings())
        damaged[43 * 512 + 300] ^= 1
        self.source.with_name('mode').write_bytes(damaged)
        self.assertEqual(self.run_tool('usb-source', self.dir / 'mode').returncode, 1)

    def test_default_payload_has_no_replacement_files(self):
        card = self.card('default.img', replacement=False)
        for name in ('REPLACE.SH', 'A5KBOOT', 'ENGHOST', 'REPLACE.LOG', 'REPLACE.MD5'):
            self.assertEqual(self.run_tool('resolve', card, 'A5K/' + name).returncode, 1)


class ScriptTests(unittest.TestCase):
    text = (LAUNCHER / 'REPLACE.SH').read_text()

    def extent(self, line, status=0, minimum=1000):
        helpers = self.text[self.text.index('is_tmpfs()'):self.text.index('# ---------------------------------------------------------------- entry')]
        with tempfile.TemporaryDirectory() as directory:
            stub = Path(directory) / 'a5kstore'
            stub.write_text("#!/bin/sh\necho '%s'\nexit %d\n" % (line, status))
            stub.chmod(0o755)
            return subprocess.run(['sh', '-uc', 'DISK=disk\n%s\nextent FILE %d' % (helpers, minimum)],
                                  cwd=directory, capture_output=True, text=True)

    def test_extent_parsing(self):
        good = 'fs=exfat part_lba=32768 lba=52480 bytes=604110848 sectors=1179904 contiguous=1 extents=1'
        result = self.extent(good)
        self.assertEqual((result.returncode, result.stdout), (0, 'exfat 52480 1179904\n'))
        for old, new in (('contiguous=1', 'contiguous=0'), ('extents=1', 'extents=2'), ('lba=52480', 'lba=0'),
                         ('lba=52480', 'lba='), ('lba=52480', 'lba=5x'), ('sectors=1179904', 'sectors=999'),
                         ('fs=exfat', 'fs=ntfs'), ('sectors=1179904', ''), ('bytes=604110848', 'bytes=-1')):
            line = good.replace(' ' + old, ' ' + new) if not old.startswith('fs') else good.replace(old, new)
            self.assertNotEqual(line, good)
            self.assertNotEqual(self.extent(line).returncode, 0, line)
        self.assertNotEqual(self.extent(good, status=2).returncode, 0)

    def test_setting_is_writable_only_behind_the_guard(self):
        self.assertNotIn('remount,rw', self.text)
        self.assertEqual(self.text.count('-o rw'), 1)
        self.assertLess(self.text.index('\nGUARD=up\n'), self.text.index('-o rw'))

    def test_no_fixture_addresses(self):
        for number in ('16512', '1196224', '1196232', '43008', '44032', '1222912', '1223936', '1179712', '1179904'):
            self.assertNotIn(number, self.text)


if __name__ == '__main__':
    unittest.main()
