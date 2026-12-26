#!/usr/bin/env python3
"""Assemble the Card-CFW A5K/ payload as a directory tree, to ADD to a card that
already holds data (no reformat, no wipe) - e.g. the operator's own exFAT SDXC.

    mkpayload_dir.py OUTDIR [--build DIR] [--launch FILE] [--no-ui] [--no-resync]
                     [--no-usbx] [--usbx FILE] [--usbx-key FILE] [--no-assets]

It writes OUTDIR/A5K/ with the same files and MD5SUMS that mkcard.py puts in a card
image. Copy that A5K/ folder to the root of the card (the camera mounts the card at
/android/mnt/sdcard, so the launcher reads /android/mnt/sdcard/A5K). Unlike mkcard.py
this never formats anything: it only creates files.

EMUNAND.BIN and SETTING.IMG are written sparse and zero-filled (no store header).
That is enough for:
  * the APK's payload-valid gate (presence + size + md5 of the modules), so the
    "[down] load only the USB channel" action is offered; and
  * the launcher's `A5K_PARTS=usbx` path, which injects only a5kusbx.so and never
    resolves EMUNAND.BIN - so the store's contiguity and header do not matter.
For the FULL emuNAND (A5K_PARTS with `emunand`), two more things are needed and are
NOT done here, because they depend on where the files land on the real card:
  1. EMUNAND.BIN must be ONE contiguous extent (>= 1,179,656 sectors). exFAT allocates
     contiguously when a large enough free run exists; verify on the camera with
     `a5kstore resolve /dev/mmca A5K/EMUNAND.BIN` (the launcher does this and refuses
     safely - camera stays stock - if it is fragmented).
  2. the store header must be written in place once:
     `a5kstore hdr /android/mnt/sdcard/A5K/EMUNAND.BIN <lba>` with the <lba> that
     `a5kstore resolve` reports. The launcher prints this exact command when the header
     is missing. See emunand/launcher/README.md "Real camera: what differs".
"""
import argparse, hashlib, importlib.util, os, struct, sys
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
EMUNAND = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(EMUNAND, '..', '..', '..'))
NEED_SECT = 8 + 131072 * 9        # EMUNAND.BIN minimum (= mkcard NEED_SECT / launcher NEED)
LOVL_SECT = 8 + 26624             # SETTING.IMG (header area + nflasha2 overlay)


_spec = importlib.util.spec_from_file_location('replacement_payload', os.path.join(HERE, 'replacement_payload.py'))
REPLACEMENT = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(REPLACEMENT)
_spec = importlib.util.spec_from_file_location('assets_payload', os.path.join(HERE, 'assets_payload.py'))
ASSETS = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ASSETS)


def sparse(path, nbytes):
    with open(path, 'wb') as f:
        f.truncate(nbytes)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('outdir')
    ap.add_argument('--build', default=os.path.join(EMUNAND, 'build'))
    ap.add_argument('--launch', default=os.path.join(HERE, 'LAUNCH.SH'))
    ap.add_argument('--ui-so', default=os.path.join(EMUNAND, '..', 'platform', 'a5000-inproc', 'build', 'a5kinproc.so'))
    ap.add_argument('--no-ui', action='store_true')
    ap.add_argument('--resync-so', default=os.path.join(EMUNAND, '..', 'platform', 'a5000-inproc', 'build', 'a5kresync.so'))
    ap.add_argument('--no-resync', action='store_true')
    ap.add_argument('--usbx', default=os.path.join(EMUNAND, '..', 'usb', 'build', 'a5kusbx.so'))
    ap.add_argument('--no-usbx', action='store_true')
    ap.add_argument('--usbx-key', help='file with the USB channel secret -> A5K/USBX.KEY')
    ap.add_argument('--inject', default=os.path.join(REPO, 'packages', 'emulator', 'tools', 'a5kinject'))
    ap.add_argument('--assets', default=os.path.join(EMUNAND, '..', 'uicore', 'build', 'assets'))
    ap.add_argument('--no-assets', action='store_true')
    REPLACEMENT.add_arguments(ap)
    a = ap.parse_args()
    try:
        replacement = REPLACEMENT.from_arguments(a)
    except ValueError as error:
        ap.error(str(error))

    ui = None if a.no_ui else a.ui_so
    resync = None if a.no_resync else a.resync_so
    usbx = None if (a.no_usbx or not os.path.isfile(a.usbx)) else a.usbx
    assets = None if (a.no_assets or a.no_ui or not os.path.isdir(a.assets)) else a.assets

    try:
        ui_data = Path(ui).read_bytes() if assets else None
        asset_payload = ASSETS.read_assets(assets, ui_data) if assets else None
    except (OSError, ValueError) as error:
        ap.error(str(error))

    out = Path(a.outdir) / 'A5K'
    out.mkdir(parents=True, exist_ok=True)

    # big files first (contiguity is the camera's / exFAT's job; here just create them)
    sparse(out / 'EMUNAND.BIN', NEED_SECT * 512)
    sparse(out / 'SETTING.IMG', LOVL_SECT * 512)

    files = [('EMUNAND.KO', os.path.join(a.build, 'a5k_emunand.ko')),
             ('BKRELOAD.KO', os.path.join(a.build, 'a5k_bkreload.ko')),
             ('A5KSTORE', os.path.join(a.build, 'a5kstore')),
             ('LAUNCH.SH', a.launch)]
    if ui:
        files += [('A5KUI.SO', ui)]
    if resync:
        files += [('A5KRSYNC.SO', resync)]
    if usbx:
        files += [('A5KUSBX.SO', usbx)]
    if ui or resync or usbx:
        files += [('A5KINJ', a.inject)]

    sums = []
    good = {}
    for name, src in files:
        data = good[name] = ui_data if name == 'A5KUI.SO' and ui_data is not None else Path(src).read_bytes()
        (out / name).write_bytes(data)
        if name != 'LAUNCH.SH':
            sums.append('%s  %s\n' % (hashlib.md5(data).hexdigest(), name))
    (out / 'MD5SUMS').write_bytes(''.join(sums).encode())

    if a.usbx_key:
        k = open(a.usbx_key, 'rb').read()
        assert 16 <= len(k.rstrip(b'\r\n')) <= 64, 'USBX.KEY must be 16..64 bytes'
        (out / 'USBX.KEY').write_bytes(k)

    if asset_payload is not None:
        ad = out / 'ASSETS'
        ad.mkdir(exist_ok=True)
        for alias, data, _ in asset_payload:
            (ad / alias).write_bytes(data)

    if replacement:
        for name, data in REPLACEMENT.contents(replacement, good):
            (out / name).write_bytes(data)

    print('wrote', out)
    for name, _ in files:
        print('  %-12s' % name)
    for line in sums:
        print('  md5 ' + line.rstrip())
    print('  EMUNAND.BIN %d bytes (sparse, zero, no header)' % (NEED_SECT * 512))
    print('  SETTING.IMG %d bytes (sparse, zero)' % (LOVL_SECT * 512))
    if a.usbx_key:
        print('  USBX.KEY (not in MD5SUMS)')
    if replacement:
        print('  REPLACE.SH A5KBOOT ENGHOST REPLACE.LOG REPLACE.MD5 (im.elf-free start, not run on hardware)')
    if ui and assets:
        print('  ASSETS/ (8.3 aliases)')
    print('\nCopy %s to the card root. For A5K_PARTS=usbx ([down]) nothing more is needed.' % out)
    print('For the full emuNAND, set the store header on the camera once:')
    print('  a5kstore resolve /dev/mmca A5K/EMUNAND.BIN   # read its LBA, check contiguous=1')
    print('  a5kstore hdr /android/mnt/sdcard/A5K/EMUNAND.BIN <lba>')


if __name__ == '__main__':
    sys.exit(main())
