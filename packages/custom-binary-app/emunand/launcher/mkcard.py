#!/usr/bin/env python3
"""Build an emulator SD-card image carrying the card-CFW payload: emuNAND + custom UI (docs/RE/boot/0020, 0022).

    mkcard.py OUT.img [--filesystem {fat32,exfat}] [--size-gib N] [--build DIR]
                      [--launch FILE] [--damage MODE[,MODE..]]
                      [--ui-so FILE] [--ui-inject FILE] [--no-ui] [--assets DIR] [--no-assets]
                      [--resync-so FILE] [--no-resync] [--usbx FILE] [--no-usbx] [--usbx-key FILE]
    mkcard.py --damage-existing MODE IMG          (damage the payload of an existing card)

The default image is 4 GiB MBR + FAT32 (32 KiB clusters). The optional exFAT
emulator image defaults to 64 GiB and uses mkfs.exfat for its boot region and
metadata. FuFsys mounts both layouts at /android/mnt/sdcard.

Layout (8.3 names, upper case, short entries only):
    A5K/EMUNAND.BIN   physical page store, contiguous, >= 1,179,656 sectors; sector 0 carries
                      the A5KEMUNAND01 header with the file's absolute LBA (= `a5kstore hdr`)
    A5K/SETTING.IMG   logical-overlay image, contiguous, 8 header sectors + 26624 sectors,
                      all zero (= not enrolled; the launcher enrolls on first run)
    A5K/EMUNAND.KO    a5k_emunand.ko   (unpatched; the launcher patches its tmpfs copy)
    A5K/BKRELOAD.KO   a5k_bkreload.ko
    A5K/A5KSTORE      static ARM a5kstore
    A5K/LAUNCH.SH     the launcher
    A5K/A5KUI.SO      Track B custom UI, a5kinproc.so (omitted with --no-ui)
    A5K/A5KRSYNC.SO   engine resync after the settings reload and the session's USB storage gate,
                      a5kresync.so (docs/RE/settings/0005, usb/0005 §9). Required for the emuNAND:
                      without it the launcher refuses part 1 (omitted with --no-resync, tests only)
    A5K/A5KUSBX.SO    USB command channel a5kusbx.so (packages/custom-binary-app/usb; docs/RE/usb/0002;
                      default usb/build/a5kusbx.so when it exists, omitted with --no-usbx)
    A5K/USBX.KEY      shared secret of the USB channel (--usbx-key FILE; 16..64 bytes, never md5-listed)
    A5K/A5KINJ        static ARM a5kinject (ptrace dlopen injector; omitted when none of
                      A5KUI.SO / A5KRSYNC.SO / A5KUSBX.SO is placed)
    A5K/ASSETS/       UI font/icon atlases (icons.bin, font_*.bin under their 8.3 aliases
                      FUI12.BIN, FOSD15.BIN, ...; omitted with --no-assets or --no-ui)
    A5K/MD5SUMS       md5 of EMUNAND.KO, BKRELOAD.KO, A5KSTORE, A5KUI.SO, A5KRSYNC.SO, A5KUSBX.SO, A5KINJ
                      (checked on the tmpfs copies)

With --replacement (opt-in, im.elf-free start; see REPLACE.SH) five more files are added:
    A5K/REPLACE.SH, A5K/A5KBOOT, A5K/ENGHOST, A5K/REPLACE.LOG (preallocated), A5K/REPLACE.MD5

Damage modes (negative tests): emuhdr (zero the store header), fragment (SETTING.IMG in two
runs), truncate (SETTING.IMG 1024 sectors short), noko (EMUNAND.KO absent), badmd5 (wrong
EMUNAND.KO md5 in MD5SUMS), uibad (one byte of A5KUI.SO flipped on the card, MD5SUMS keeps the
good sum). --damage-existing supports emuhdr and lovlhdr (corrupt the overlay header's
self-LBA) on an already-used card, keeping the rest of its contents.
"""
import argparse, hashlib, importlib.util, os, struct, subprocess, sys, tempfile
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
EMUNAND = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(EMUNAND, '..', '..', '..'))
NEED_SECT = 8 + 131072 * 9            # store: header + 131072 rows x 9 sectors
LOVL_SECT = 8 + 26624                 # overlay image: header area + /setting (nflasha2)
DATE = ((2026 - 1980) << 9) | (12 << 5) | 12
EOC = 0x0FFFFFFF


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m


def load_mksd():
    return load_module('mksd', os.path.join(REPO, 'packages', 'emulator', 'tools', 'mksd.py'))


class Fat32:
    def __init__(self, path):
        self.f = open(path, 'r+b')
        mbr = self.rd(0, 512)
        self.part = struct.unpack_from('<I', mbr, 446 + 8)[0]
        bs = self.rd(self.part * 512, 512)
        assert bs[82:90] == b'FAT32   ', 'not FAT32'
        self.sc = bs[13]; self.rsc = struct.unpack_from('<H', bs, 14)[0]; self.nfat = bs[16]
        self.sf = struct.unpack_from('<I', bs, 36)[0]; self.root = struct.unpack_from('<I', bs, 44)[0]
        tot = struct.unpack_from('<I', bs, 32)[0]
        self.data = self.part + self.rsc + self.nfat * self.sf
        self.nclus = (tot - self.rsc - self.nfat * self.sf) // self.sc
        self.cb = self.sc * 512

    def rd(self, off, n):
        self.f.seek(off); return self.f.read(n)

    def wr(self, off, b):
        self.f.seek(off); self.f.write(b)

    def lba(self, c):
        return self.data + (c - 2) * self.sc

    def get(self, c):
        return struct.unpack('<I', self.rd((self.part + self.rsc) * 512 + c * 4, 4))[0] & 0x0FFFFFFF

    def put(self, c, v):
        for k in range(self.nfat):
            self.wr((self.part + self.rsc + k * self.sf) * 512 + c * 4, struct.pack('<I', v))

    def chain(self, clusters):
        for i, c in enumerate(clusters):
            self.put(c, clusters[i + 1] if i + 1 < len(clusters) else EOC)

    def first_free(self, start=3):
        c = start
        while self.get(c):
            c += 1
        return c

    def alloc_run(self, n, start=3):
        c = self.first_free(start)
        while True:
            if all(self.get(c + i) == 0 for i in range(n)):
                return list(range(c, c + n))
            c = self.first_free(c + 1)

    @staticmethod
    def entry(name83, attr, clus, size, nt=0):
        e = bytearray(32)
        e[0:11] = name83; e[11] = attr; e[12] = nt      # nt: 0x08 base / 0x10 ext shown lower case
        struct.pack_into('<HHHHHHHI', e, 14, 0, DATE, DATE, clus >> 16, 0, DATE, clus & 0xFFFF, size)
        return bytes(e)

    def add_entry(self, dir_clus, ent):
        c = dir_clus
        while True:
            base = self.lba(c) * 512
            for i in range(0, self.cb, 32):
                if self.rd(base + i, 1)[0] in (0x00, 0xE5):
                    self.wr(base + i, ent); return
            n = self.get(c)
            if n >= 0x0FFFFFF8:
                raise RuntimeError('directory full (no growth implemented)')
            c = n

    def mkdir(self, parent, name, nt=0):
        c = self.alloc_run(1)[0]
        self.chain([c])
        self.wr(self.lba(c) * 512, b'\0' * self.cb)
        self.wr(self.lba(c) * 512, self.entry(b'.          ', 0x10, c, 0) +
                self.entry(b'..         ', 0x10, 0 if parent == self.root else parent, 0))
        self.add_entry(parent, self.entry(n83(name), 0x10, c, 0, nt))
        return c

    def add_file(self, parent, name, size, data, runs=None, nt=0):
        ncl = max(1, -(-size // self.cb))
        if runs is None:
            clusters = self.alloc_run(ncl)
        else:                                  # two runs, one free gap
            first = self.alloc_run(ncl // 2)
            gap = first[-1] + 2
            clusters = first + list(range(gap, gap + ncl - len(first)))
        self.chain(clusters)
        if data is not None:
            for i, c in enumerate(clusters):
                chunk = data[i * self.cb:(i + 1) * self.cb]
                if chunk:
                    self.wr(self.lba(c) * 512, chunk.ljust(self.cb, b'\0'))
        self.add_entry(parent, self.entry(n83(name), 0x20, clusters[0], size, nt))
        return self.lba(clusters[0]), 1 + sum(b != a + 1 for a, b in zip(clusters, clusters[1:]))

    def finish(self):
        for s in (self.part + 1, self.part + 7):        # FSInfo: free count / next free unknown
            fsi = bytearray(self.rd(s * 512, 512))
            struct.pack_into('<II', fsi, 488, 0xFFFFFFFF, 0xFFFFFFFF)
            self.wr(s * 512, bytes(fsi))
        self.f.flush(); os.fsync(self.f.fileno()); self.f.close()


def n83(name):
    b, _, e = name.partition('.')
    assert 1 <= len(b) <= 8 and len(e) <= 3 and name == name.upper(), name
    return (b.ljust(8) + e.ljust(3)).encode()


REPLACEMENT = load_module('replacement_payload', os.path.join(HERE, 'replacement_payload.py'))


def pack(fs, bdir, launch, damage, ui, assets, resync, inject, usbx, usbx_key, replacement=None, filler_mib=0):
    if filler_mib:                        # a card in use: moves every payload extent
        fs.add_file(fs.root, 'FILLER.BIN', filler_mib << 20, None)
    d = fs.mkdir(fs.root, 'A5K')
    report = {}

    def add_file(name, size, data=None, runs=None, parent=None, nt=0):
        lba, run_count = fs.add_file(d if parent is None else parent, name, size, data, runs, nt)
        report[name] = (lba, size // 512, run_count)
        return lba

    # big files first, so they sit in one contiguous run each
    emu_sect = -(-NEED_SECT * 512 // fs.cb) * fs.cb // 512
    e_lba = add_file('EMUNAND.BIN', emu_sect * 512)
    if 'emuhdr' not in damage:
        fs.wr(e_lba * 512, b'A5KEMUNAND01' + struct.pack('<II', e_lba, emu_sect))
    lovl = LOVL_SECT - (1024 if 'truncate' in damage else 0)
    add_file('SETTING.IMG', lovl * 512, runs=2 if 'fragment' in damage else None)

    files = [('EMUNAND.KO', os.path.join(bdir, 'a5k_emunand.ko')),
             ('BKRELOAD.KO', os.path.join(bdir, 'a5k_bkreload.ko')),
             ('A5KSTORE', os.path.join(bdir, 'a5kstore')),
             ('LAUNCH.SH', launch)]
    if ui:
        files += [('A5KUI.SO', ui)]
    if resync:
        files += [('A5KRSYNC.SO', resync)]
    if usbx:
        files += [('A5KUSBX.SO', usbx)]
    if ui or resync or usbx:
        files += [('A5KINJ', inject)]
    sums = []
    good = {}
    for name, src in files:
        data = good[name] = open(src, 'rb').read()
        if name != 'LAUNCH.SH':
            md5 = hashlib.md5(data).hexdigest()
            if name == 'EMUNAND.KO' and 'badmd5' in damage:
                md5 = '0' * 32
            sums.append('%s  %s\n' % (md5, name))
        if name == 'EMUNAND.KO' and 'noko' in damage:
            continue
        if name == 'A5KUI.SO' and 'uibad' in damage:
            b = bytearray(data); b[len(b) // 2] ^= 0xFF; data = bytes(b)
        add_file(name, len(data), data)
    s = ''.join(sums).encode()
    add_file('MD5SUMS', len(s), s)
    if usbx_key:
        k = open(usbx_key, 'rb').read()
        assert 16 <= len(k.rstrip(b'\r\n')) <= 64, 'USBX.KEY must be 16..64 bytes'
        add_file('USBX.KEY', len(k), k)
    if ui and assets:
        ad = fs.mkdir(d, 'ASSETS', nt=0x08)   # FAT32 case flags; exFAT stores uppercase
        for fn in sorted(os.listdir(assets)):
            if not fn.endswith('.bin'):
                continue
            data = open(os.path.join(assets, fn), 'rb').read()
            if fn == 'icons.bin':
                add_file('ICONS.BIN', len(data), data, parent=ad, nt=0x18)
            else:                                         # = uicore shortAlias(): font_ui_12.bin -> FUI12.BIN
                alias = ('F' + fn[5:] if fn.startswith('font_') else fn).replace('_', '').upper()
                add_file(alias, len(data), data, parent=ad)
    if replacement:
        for name, data in REPLACEMENT.contents(replacement, good):
            if name == 'REPLACE.MD5' and 'badmd5' in damage:
                data = b'0' * 32 + data[32:]
            add_file(name, len(data), data)
    fs.finish()
    return report, sums


def build(out, gib, bdir, launch, damage, ui=None, assets=None, resync=None, inject=None,
          usbx=None, usbx_key=None, filesystem="fat32", replacement=None, filler_mib=0):
    payload = (bdir, launch, damage, ui, assets, resync, inject, usbx, usbx_key, replacement, filler_mib)
    if filesystem == "exfat":
        if "fragment" in damage:
            raise ValueError("fragment damage is available for FAT32 images")
        output = Path(out)
        if output.exists() or output.is_symlink():
            raise FileExistsError(f"exFAT output already exists: {output}")
        exfat = load_module('mkcard_exfat', os.path.join(HERE, 'mkcard_exfat.py'))
        with tempfile.TemporaryDirectory(dir=output.parent, prefix='.mkcard-') as temp:
            image = Path(temp) / 'card.img'
            exfat.format_disk(image, gib)
            with image.open('r+b') as file:
                report, sums = pack(exfat.ExFat(file), *payload)
            os.link(image, output)
    else:
        load_mksd().mksd(out, gib, 'A5KCARD')
        fs = Fat32(out)
        with fs.f:
            report, sums = pack(fs, *payload)

    for k, (lba, sect, runs) in report.items():
        print('%-12s lba=%-8d sectors=%-8d runs=%d' % (k, lba, sect, runs))
    for line in sums:
        print('md5 ' + line.rstrip())
    print('card', out, 'damage=%s' % (','.join(sorted(damage)) or 'none'))


def find(fs, name):
    d = None
    for path in (('A5K',), ('A5K', name)):
        c = fs.root if d is None else d
        want = n83(path[-1])
        base = fs.lba(c) * 512
        for i in range(0, fs.cb, 32):
            e = fs.rd(base + i, 32)
            if e[0:11] == want:
                d = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]
                break
        else:
            raise SystemExit('%s not found' % '/'.join(path))
    return fs.lba(d)


def damage_existing(mode, img):
    fs = Fat32(img)
    if mode == 'emuhdr':
        lba = find(fs, 'EMUNAND.BIN'); fs.wr(lba * 512, b'\0' * 512)
    elif mode == 'lovlhdr':
        lba = find(fs, 'SETTING.IMG')
        h = bytearray(fs.rd(lba * 512, 512))
        assert h[:9] == b'A5KLOVL01', 'no overlay header to corrupt'
        struct.pack_into('<I', h, 12, lba + 1); fs.wr(lba * 512, bytes(h))
    else:
        raise SystemExit('unknown mode ' + mode)
    fs.f.flush(); fs.f.close()
    print('damaged', img, mode, 'at lba', lba)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('out', nargs='?')
    ap.add_argument('--filesystem', choices=('fat32', 'exfat'), default='fat32')
    ap.add_argument('--size-gib', type=int, help='size in GiB (default: 4 for FAT32, 64 for exFAT)')
    ap.add_argument('--build', default=os.path.join(EMUNAND, 'build'))
    ap.add_argument('--launch', default=os.path.join(HERE, 'LAUNCH.SH'))
    ap.add_argument('--damage', default='')
    ap.add_argument('--ui-so', default=os.path.join(EMUNAND, '..', 'platform', 'a5000-inproc', 'build', 'a5kinproc.so'))
    ap.add_argument('--ui-inject', default=os.path.join(REPO, 'packages', 'emulator', 'tools', 'a5kinject'))
    ap.add_argument('--no-ui', action='store_true', help='no A5KUI.SO / ASSETS (emuNAND only)')
    ap.add_argument('--resync-so', default=os.path.join(EMUNAND, '..', 'platform', 'a5000-inproc', 'build', 'a5kresync.so'))
    ap.add_argument('--no-resync', action='store_true', help='no A5KRSYNC.SO (tests only: the launcher then refuses part 1, camera stays stock)')
    ap.add_argument('--usbx', default=os.path.join(EMUNAND, '..', 'usb', 'build', 'a5kusbx.so'))
    ap.add_argument('--no-usbx', action='store_true', help='no A5KUSBX.SO (USB channel)')
    ap.add_argument('--usbx-key', help='file with the USB channel secret -> A5K/USBX.KEY')
    ap.add_argument('--assets', default=os.path.join(EMUNAND, '..', 'uicore', 'build', 'assets'))
    ap.add_argument('--no-assets', action='store_true')
    ap.add_argument('--filler-mib', type=int, default=0, help='put a file of this size before the payload (tests)')
    REPLACEMENT.add_arguments(ap)
    ap.add_argument('--damage-existing', nargs=2, metavar=('MODE', 'IMG'),
                    help='damage an existing FAT32 image')
    a = ap.parse_args()
    if a.damage_existing:
        damage_existing(*a.damage_existing); sys.exit(0)
    if not a.out:
        ap.error('OUT.img required')
    dm = set(x for x in a.damage.split(',') if x)
    bad = dm - {'emuhdr', 'fragment', 'truncate', 'noko', 'badmd5', 'uibad'}
    if bad:
        ap.error('unknown damage mode(s): %s' % ','.join(sorted(bad)))
    ui = None if a.no_ui else a.ui_so
    resync = None if a.no_resync else a.resync_so
    assets = None if (a.no_assets or not os.path.isdir(a.assets)) else a.assets
    usbx = None if (a.no_usbx or not os.path.isfile(a.usbx)) else a.usbx
    gib = a.size_gib if a.size_gib is not None else (64 if a.filesystem == 'exfat' else 4)
    try:
        build(a.out, gib, a.build, a.launch, dm, ui, assets, resync, a.ui_inject, usbx,
              a.usbx_key, filesystem=a.filesystem, replacement=REPLACEMENT.from_arguments(a), filler_mib=a.filler_mib)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        ap.error(str(error))
