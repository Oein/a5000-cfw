"""Opt-in files for the im.elf-free start (REPLACE.SH), shared by mkcard.py and mkpayload_dir.py.

REPLACE.MD5 is separate from MD5SUMS, so the default Card CFW files stay byte-identical.
"""
import hashlib
import os

HERE = os.path.dirname(os.path.abspath(__file__))
FIRMWARE = os.path.abspath(os.path.join(HERE, '..', '..', '..', 'custom-firmware'))
ENGINE = os.path.join(FIRMWARE, 'build', 'engine_host-replacement-enroll-shutdown')
TOOL = os.path.join(HERE, '..', 'build', 'a5kboot')
LOG_BYTES = 65536
SHARED = ('EMUNAND.KO', 'BKRELOAD.KO', 'A5KUI.SO')


def add_arguments(parser):
    parser.add_argument('--replacement', action='store_true',
                        help='also add REPLACE.SH, A5KBOOT, ENGHOST, REPLACE.LOG and REPLACE.MD5 '
                             '(im.elf-free start; needs the UI; not run on hardware yet)')
    parser.add_argument('--engine-host', default=ENGINE)
    parser.add_argument('--boot-tool', default=TOOL)
    parser.add_argument('--handover', help='also add this a5k_handover.ko as HANDOVER.KO '
                                           '(entry from a stock boot, docs/RE/boot/0033)')
    parser.add_argument('--replace-sh', default=os.path.join(HERE, 'REPLACE.SH'))


def from_arguments(args):
    if not args.replacement:
        return None
    if args.no_ui:
        raise ValueError('--replacement needs the UI (drop --no-ui)')
    files = [('REPLACE.SH', args.replace_sh), ('A5KBOOT', args.boot_tool), ('ENGHOST', args.engine_host)]
    return files + ([('HANDOVER.KO', args.handover)] if args.handover else [])


def contents(files, shared):
    """Yield (name, bytes). `shared` maps the default payload names to their good contents."""
    data = [(name, open(path, 'rb').read()) for name, path in files]
    listed = data + [(name, shared[name]) for name in SHARED + (('A5KUSBX.SO',) if 'A5KUSBX.SO' in shared else ())]
    yield from data
    yield 'REPLACE.LOG', b'\n' * LOG_BYTES
    yield 'REPLACE.MD5', ''.join(
        '%s  %s\n' % (hashlib.md5(body).hexdigest(), name) for name, body in listed).encode()
