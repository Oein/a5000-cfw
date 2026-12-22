#!/usr/bin/env python3
"""Stdlib-only MP4 audit for emulator movie recordings.

Walks the ISO BMFF box tree, reads every track's sample tables and checks
that each sample lies inside the file. For AVC tracks it splits every sample
into its length-prefixed NAL units (size from avcC), requires the NAL lengths
to add up to the sample size, decodes the SPS dimensions and compares IDR
pictures with the sync-sample table. For AAC tracks it reads the
AudioSpecificConfig from esds and checks that no sample is empty.

It does not decode pictures or sound. Use it where no FFmpeg is available,
or as an independent check next to it.

    python3 -I mp4audit.py FILE.MP4 [--json] [--min-samples N]

Exit status: 0 = every track has at least N samples (default 1) and passed
the checks, 1 = a check failed, 2 = the file could not be parsed.
"""
import json
import struct
import sys

CONTAINERS = {b'moov', b'trak', b'mdia', b'minf', b'stbl', b'dinf',
              b'edts', b'udta', b'mvex', b'moof', b'traf'}
AAC_RATES = [96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
             16000, 12000, 11025, 8000, 7350]


class Bad(Exception):
    pass


def boxes(data, start, end):
    pos = start
    while pos + 8 <= end:
        size, kind = struct.unpack_from('>I4s', data, pos)
        hdr = 8
        if size == 1:
            if pos + 16 > end:
                raise Bad('truncated largesize at %#x' % pos)
            size = struct.unpack_from('>Q', data, pos + 8)[0]
            hdr = 16
        elif size == 0:
            size = end - pos
        if size < hdr or pos + size > end:
            raise Bad('box %r at %#x has size %d past %#x' %
                      (kind, pos, size, end))
        yield kind, pos, pos + hdr, pos + size
        pos += size
    if pos != end:
        raise Bad('%d trailing bytes at %#x' % (end - pos, pos))


def tree(data, start, end, depth=0, out=None):
    out = [] if out is None else out
    for kind, pos, body, stop in boxes(data, start, end):
        out.append((depth, kind, pos, stop - pos))
        if kind in CONTAINERS:
            tree(data, body, stop, depth + 1, out)
    return out


def child(data, body, stop, kind):
    for k, _, b, s in boxes(data, body, stop):
        if k == kind:
            return b, s
    return None


def path(data, body, stop, *kinds):
    for kind in kinds:
        found = child(data, body, stop, kind)
        if found is None:
            return None
        body, stop = found
    return body, stop


def full(data, body):
    return data[body], body + 4  # version, payload start


def read_bits(buf):
    """Exp-Golomb reader over an RBSP (emulation bytes removed)."""
    rbsp = bytearray()
    zeros = 0
    for b in buf:
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        rbsp.append(b)
        zeros = zeros + 1 if b == 0 else 0
    state = {'pos': 0}

    def bit():
        p = state['pos']
        if p >= len(rbsp) * 8:
            raise Bad('SPS ends early')
        state['pos'] = p + 1
        return (rbsp[p >> 3] >> (7 - (p & 7))) & 1

    def bits(n):
        v = 0
        for _ in range(n):
            v = (v << 1) | bit()
        return v

    def ue():
        n = 0
        while bit() == 0:
            n += 1
            if n > 31:
                raise Bad('bad exp-Golomb code')
        return (1 << n) - 1 + bits(n)

    def se():
        v = ue()
        return (v + 1) // 2 if v & 1 else -(v // 2)
    return bits, ue, se


def parse_sps(nal):
    bits, ue, se = read_bits(nal[1:])
    profile = bits(8)
    bits(8)
    level = bits(8)
    ue()
    chroma = 1
    if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134):
        chroma = ue()
        if chroma == 3:
            bits(1)
        ue()
        ue()
        bits(1)
        if bits(1):
            for i in range(8 if chroma != 3 else 12):
                if bits(1):
                    last, nxt = 8, 8
                    for _ in range(16 if i < 6 else 64):
                        if nxt:
                            nxt = (last + se() + 256) % 256
                        last = nxt or last
    ue()
    poc = ue()
    if poc == 0:
        ue()
    elif poc == 1:
        bits(1)
        se()
        se()
        for _ in range(ue()):
            se()
    ue()
    bits(1)
    mbw = ue() + 1
    mbh = ue() + 1
    frame_mbs_only = bits(1)
    if not frame_mbs_only:
        bits(1)
    bits(1)
    width = mbw * 16
    height = mbh * 16 * (2 - frame_mbs_only)
    if bits(1):
        cl, cr, ct, cb = ue(), ue(), ue(), ue()
        sx = 1 if chroma == 0 or chroma == 3 else 2
        sy = (1 if chroma in (0, 3) or chroma == 2 else 2) * \
            (2 - frame_mbs_only)
        width -= sx * (cl + cr)
        height -= sy * (ct + cb)
    return {'profile_idc': profile, 'level_idc': level, 'width': width,
            'height': height, 'frame_mbs_only': frame_mbs_only}


def parse_avcc(data, b, s):
    if s - b < 7 or data[b] != 1:
        raise Bad('avcC version is not 1')
    cfg = {'profile': data[b + 1], 'level': data[b + 3],
           'length_size': (data[b + 4] & 3) + 1, 'sps': [], 'pps': []}
    p = b + 6
    for key, count in (('sps', data[b + 5] & 0x1f), ('pps', None)):
        if count is None:
            if p >= s:
                raise Bad('avcC ends before the PPS count')
            count = data[p]
            p += 1
        for _ in range(count):
            n = struct.unpack_from('>H', data, p)[0]
            if p + 2 + n > s:
                raise Bad('avcC parameter set past the box')
            cfg[key].append(bytes(data[p + 2:p + 2 + n]))
            p += 2 + n
    return cfg


def descriptor(data, p):
    tag = data[p]
    p += 1
    n = 0
    for _ in range(4):
        b = data[p]
        p += 1
        n = (n << 7) | (b & 0x7f)
        if not b & 0x80:
            break
    return tag, p, p + n


def parse_esds(data, b, s):
    p = b + 4
    tag, p, end = descriptor(data, p)
    if tag != 3:
        raise Bad('esds has no ES descriptor')
    flags = data[p + 2]
    p += 3
    if flags & 0x80:
        p += 2
    if flags & 0x40:
        p += 1 + data[p]
    if flags & 0x20:
        p += 2
    tag, p, end = descriptor(data, p)
    if tag != 4:
        raise Bad('esds has no decoder config')
    out = {'object_type': data[p]}
    p += 13
    if p < end:
        tag, p, dend = descriptor(data, p)
        if tag == 5 and dend - p >= 2:
            asc = (data[p] << 8) | data[p + 1]
            out['audio_object_type'] = asc >> 11
            idx = (asc >> 7) & 0xf
            out['sample_rate'] = AAC_RATES[idx] if idx < 13 else None
            out['channels'] = (asc >> 3) & 0xf
    return out


def u32s(data, p, n):
    return list(struct.unpack_from('>%dI' % n, data, p))


def sample_tables(data, b, s):
    t = {}
    for kind, _, bb, ss in boxes(data, b, s):
        t[kind] = (bb, ss)
    out = {}
    if b'stsz' in t:
        p = t[b'stsz'][0] + 4
        fixed, count = struct.unpack_from('>II', data, p)
        out['sizes'] = [fixed] * count if fixed else u32s(data, p + 8, count)
    elif b'stz2' in t:
        raise Bad('stz2 is not supported')
    else:
        raise Bad('no stsz')
    if b'stco' in t:
        p = t[b'stco'][0] + 4
        n = struct.unpack_from('>I', data, p)[0]
        out['chunks'] = u32s(data, p + 4, n)
    elif b'co64' in t:
        p = t[b'co64'][0] + 4
        n = struct.unpack_from('>I', data, p)[0]
        out['chunks'] = list(struct.unpack_from('>%dQ' % n, data, p + 4))
    else:
        raise Bad('no stco/co64')
    p = t[b'stsc'][0] + 4
    n = struct.unpack_from('>I', data, p)[0]
    out['stsc'] = [tuple(u32s(data, p + 4 + 12 * i, 3)) for i in range(n)]
    p = t[b'stts'][0] + 4
    n = struct.unpack_from('>I', data, p)[0]
    out['stts'] = [tuple(u32s(data, p + 4 + 8 * i, 2)) for i in range(n)]
    if b'stss' in t:
        p = t[b'stss'][0] + 4
        n = struct.unpack_from('>I', data, p)[0]
        out['stss'] = u32s(data, p + 4, n)
    out['stsd'] = t[b'stsd']
    return out


def offsets(tab):
    sizes, chunks, stsc = tab['sizes'], tab['chunks'], tab['stsc']
    result = []
    i = 0
    for ci, base in enumerate(chunks, 1):
        per = None
        for first, count, _ in stsc:
            if first <= ci:
                per = count
        if per is None:
            raise Bad('stsc does not cover chunk %d' % ci)
        off = base
        for _ in range(per):
            if i >= len(sizes):
                break
            result.append((off, sizes[i]))
            off += sizes[i]
            i += 1
    if i != len(sizes):
        raise Bad('chunk map covers %d of %d samples' % (i, len(sizes)))
    return result


def audit_track(data, tb, ts, mdats, errors):
    tkhd = child(data, tb, ts, b'tkhd')
    v, p = full(data, tkhd[0])
    track_id = struct.unpack_from('>I', data, p + (16 if v else 8))[0]
    mdia = child(data, tb, ts, b'mdia')
    hdlr = child(data, *mdia, b'hdlr')
    handler = bytes(data[hdlr[0] + 8:hdlr[0] + 12]).decode('latin-1')
    mdhd = child(data, *mdia, b'mdhd')
    v, p = full(data, mdhd[0])
    if v:
        scale, dur = struct.unpack_from('>IQ', data, p + 16)
    else:
        scale, dur = struct.unpack_from('>II', data, p + 8)
    stbl = path(data, *mdia, b'minf', b'stbl')
    tab = sample_tables(data, *stbl)
    sb, ss = tab['stsd']
    entries = list(boxes(data, sb + 8, ss))
    tr = {'track_id': track_id, 'handler': handler, 'timescale': scale,
          'duration_s': round(dur / scale, 6) if scale else None,
          'codecs': [k.decode('latin-1') for k, _, _, _ in entries],
          'samples': len(tab['sizes']),
          'sample_bytes': sum(tab['sizes']),
          'min_size': min(tab['sizes']) if tab['sizes'] else 0,
          'max_size': max(tab['sizes']) if tab['sizes'] else 0,
          'stts_samples': sum(c for c, _ in tab['stts']),
          'stts_deltas': sorted({d for _, d in tab['stts']})}
    name = 'track %d (%s)' % (track_id, handler)
    if tr['stts_samples'] != tr['samples']:
        errors.append('%s: stts covers %d of %d samples' %
                      (name, tr['stts_samples'], tr['samples']))
    places = offsets(tab)
    for n, (off, size) in enumerate(places, 1):
        if size == 0:
            errors.append('%s: sample %d is empty' % (name, n))
            break
        if not any(a <= off and off + size <= z for a, z in mdats):
            errors.append('%s: sample %d [%#x,+%d] is outside mdat' %
                          (name, n, off, size))
            break
    for kind, _, eb, es in entries:
        if kind == b'avc1':
            w, h = struct.unpack_from('>HH', data, eb + 24)
            tr['sample_entry_size'] = [w, h]
            cfg_box = child(data, eb + 78, es, b'avcC')
            if cfg_box is None:
                errors.append('%s: avc1 has no avcC' % name)
                continue
            cfg = parse_avcc(data, *cfg_box)
            tr['avcC'] = {'profile': cfg['profile'], 'level': cfg['level'],
                          'length_size': cfg['length_size'],
                          'sps_bytes': [len(x) for x in cfg['sps']],
                          'pps_bytes': [len(x) for x in cfg['pps']]}
            if not cfg['sps'] or not cfg['pps']:
                errors.append('%s: avcC lacks SPS or PPS' % name)
            else:
                try:
                    tr['sps'] = parse_sps(cfg['sps'][0])
                except (Bad, IndexError) as e:
                    errors.append('%s: SPS: %s' % (name, e))
            audit_avc(data, places, cfg['length_size'], tab.get('stss'),
                      tr, name, errors)
        elif kind == b'mp4a':
            ch, bits = struct.unpack_from('>HH', data, eb + 16)
            rate = struct.unpack_from('>I', data, eb + 24)[0] >> 16
            tr['sample_entry_audio'] = {'channels': ch, 'bits': bits,
                                        'rate': rate}
            esds = child(data, eb + 28, es, b'esds')
            if esds is None:
                errors.append('%s: mp4a has no esds' % name)
            else:
                tr['esds'] = parse_esds(data, *esds)
    return tr


def audit_avc(data, places, nsize, stss, tr, name, errors):
    kinds = {}
    idr_samples = []
    for n, (off, size) in enumerate(places, 1):
        p, end, types = off, off + size, []
        while p < end:
            if p + nsize > end:
                errors.append('%s: sample %d ends inside a NAL length' %
                              (name, n))
                return
            length = int.from_bytes(data[p:p + nsize], 'big')
            p += nsize
            if length == 0 or p + length > end:
                errors.append('%s: sample %d NAL length %d at +%d does not '
                              'fit' % (name, n, length, p - off - nsize))
                return
            if data[p] & 0x80:
                errors.append('%s: sample %d forbidden_zero_bit set' %
                              (name, n))
                return
            types.append(data[p] & 0x1f)
            p += length
        for t in types:
            kinds[t] = kinds.get(t, 0) + 1
        if 5 in types:
            idr_samples.append(n)
        if not (5 in types or 1 in types):
            errors.append('%s: sample %d has no coded slice (%s)' %
                          (name, n, types))
            return
    tr['nal_types'] = {str(k): v for k, v in sorted(kinds.items())}
    tr['idr_samples'] = idr_samples[:16] + (['...'] if len(idr_samples) > 16
                                            else [])
    tr['idr_count'] = len(idr_samples)
    if stss is None:
        tr['stss'] = 'absent (every sample is sync)'
        if len(idr_samples) != len(places):
            errors.append('%s: no stss but %d of %d samples are not IDR' %
                          (name, len(places) - len(idr_samples), len(places)))
    else:
        tr['stss'] = stss[:16] + (['...'] if len(stss) > 16 else [])
        if stss != idr_samples:
            errors.append('%s: stss %s differs from IDR samples %s' %
                          (name, stss[:8], idr_samples[:8]))


def audit(data):
    errors = []
    top = list(boxes(data, 0, len(data)))
    kinds = [k for k, _, _, _ in top]
    res = {'bytes': len(data),
           'top': [k.decode('latin-1') for k in kinds]}
    if not kinds or kinds[0] != b'ftyp':
        errors.append('file does not start with ftyp')
    else:
        b = top[0][2]
        res['brand'] = bytes(data[b:b + 4]).decode('latin-1')
    mdats = [(b, s) for k, _, b, s in top if k == b'mdat']
    res['mdat_payload'] = sum(s - b for b, s in mdats)
    moov = [(b, s) for k, _, b, s in top if k == b'moov']
    if len(moov) != 1:
        raise Bad('%d moov boxes' % len(moov))
    res['tracks'] = []
    for k, _, b, s in boxes(data, *moov[0]):
        if k == b'trak':
            res['tracks'].append(audit_track(data, b, s, mdats, errors))
    res['errors'] = errors
    return res


def main(argv):
    args = [a for a in argv if not a.startswith('--')]
    want_json = '--json' in argv
    minimum = 1
    for a in argv:
        if a.startswith('--min-samples='):
            minimum = int(a.split('=', 1)[1])
    if len(args) != 1:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    with open(args[0], 'rb') as f:
        data = memoryview(f.read())
    try:
        res = audit(data)
    except (Bad, struct.error, IndexError, TypeError) as e:
        print('parse error: %s' % e, file=sys.stderr)
        return 2
    for tr in res['tracks']:
        if tr['samples'] < minimum:
            res['errors'].append('track %d (%s): %d samples < %d' %
                                 (tr['track_id'], tr['handler'],
                                  tr['samples'], minimum))
    if not res['tracks']:
        res['errors'].append('no tracks')
    if want_json:
        print(json.dumps(res, indent=1))
    else:
        print('%s: %d bytes, top %s, mdat payload %d' %
              (args[0], res['bytes'], ' '.join(res['top']),
               res['mdat_payload']))
        for tr in res['tracks']:
            print(' track %(track_id)d %(handler)s %(codecs)s: %(samples)d '
                  'samples, %(sample_bytes)d bytes (%(min_size)d..'
                  '%(max_size)d), %(duration_s)s s at %(timescale)d' % tr)
            for key in ('sample_entry_size', 'avcC', 'sps', 'nal_types',
                        'idr_count', 'stss', 'sample_entry_audio', 'esds',
                        'stts_deltas'):
                if key in tr:
                    print('   %s: %s' % (key, tr[key]))
        for e in res['errors']:
            print(' ERROR', e)
        print('PASS' if not res['errors'] else 'FAIL')
    return 0 if not res['errors'] else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
