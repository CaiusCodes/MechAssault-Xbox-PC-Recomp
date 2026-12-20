"""MechAssault's own textures, read straight from the game files, with the key the runtime gives each one
(texturedumper.cpp Key: tools/ai_textures/texkey.py). Writes sdk/runtime/gpu/ai_textures.inc, the AI list.

Every .mgf archive (zlib blocks, mgf_unzz.py) holds images as MGIc chunks: "MGIc", size, version 1, 16 zero bytes,
then a "PIC " record of tagged fields (name, length with the 8 byte head, value): ver, flgs, wdth, hgt, mips, size,
bits. bits is the picture as the console's texture holds it, level 0 first.

  py -3 ai_textures_scan.py <game folder> [--keylog log ...] [--inc out.inc] [--json out.json]
"""
import argparse
import collections
import glob
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mgf_unzz import unzz  # noqa: E402
import texkey  # noqa: E402

MIN_SIDE = 32  # texturedumper.cpp kAiMinSide

# PIC flgs -> XDK D3DFORMAT, the way the game creates the texture. Proved against XBE_KEYLOG runs (menus, Mission 1,
# an arena, the pause menu's volume sliders): bits is the texture's own memory, swizzled or block compressed. The
# others are linear (0 A8R8G8B8, 1 R5G6B5, 3 A4R4G4B4 at any size, rows 64 byte aligned: loading screens, menu cards,
# the title art, icons), listed too since j chose to upscale them (2026-12-17), or 257x257 data (4, 5), left out.
FLAGS_FORMAT = {0x100: 0x0C, 0x300: 0x0E, 0x500: 0x0F, 0x10: 0x06, 0x11: 0x05, 0x13: 0x04,
                0x0: 0x12, 0x1: 0x11, 0x3: 0x1D}


def pics(data):
    """(offset, fields) of every PIC record"""
    i = data.find(b'MGIc')
    while i >= 0:
        if data[i + 28:i + 32] == b'PIC ':
            n = struct.unpack_from('<I', data, i + 40)[0]
            p, f = i + 44, {}
            for _ in range(n):
                name = data[p:p + 4]
                ln = struct.unpack_from('<I', data, p + 4)[0]
                if ln < 8:
                    break
                f[name.decode('latin1')] = data[p + 8:p + ln]
                p += ln
            yield i, f
        i = data.find(b'MGIc', i + 1)


def names(data):
    """{data offset: path} from the archive's directory. Header (12 u32): "mgf ", version, 0, file count, file table
    bytes, file table offset, node count, node table bytes, node table offset, string bytes, string offset. A file
    entry (7 u32): ?, node, ?, ?, ?, size, offset; a node (6 i32): hash, parent, first child, next, name, file."""
    h = struct.unpack_from('<12I', data, 0)
    if h[0] != 0x2066676D:
        return {}
    nf, ft, nn, nt, sb = h[3], h[5], h[6], h[8], h[10]
    nodes = [struct.unpack_from('<6i', data, nt + 24 * k) for k in range(nn)]

    def name(o):
        e = data.find(b'\0', sb + o)
        return data[sb + o:e].decode('latin1')

    out = {}
    for k in range(nf):
        e = struct.unpack_from('<7I', data, ft + 28 * k)
        parts, i = [], e[1]
        while 0 <= i < nn:
            parts.append(name(nodes[i][4]))
            i = nodes[i][1]
        out[e[6]] = '/'.join(reversed(parts[:-1]))
    return out


def u32(b):
    return struct.unpack('<I', b[:4])[0] if len(b) >= 4 else 0


def records(folder):
    for path in sorted(glob.glob(os.path.join(folder, '*.mgf')), key=str.lower):
        data = unzz(open(path, 'rb').read())
        nm = names(data)
        for off, f in pics(data):
            if 'bits' not in f:
                continue
            yield dict(file=os.path.basename(path), offset=off, name=nm.get(off - 4, nm.get(off, '?')), flags=u32(f.get('flgs', b'')),
                       width=u32(f.get('wdth', b'')), height=u32(f.get('hgt ', b'')), mips=u32(f.get('mips', b'')),
                       size=u32(f.get('size', b'')), bits=f['bits'])


def candidate_keys(r, formats):
    """{format: bytes key} for formats whose level 0 fits in bits"""
    out = {}
    for fmt in formats:
        if fmt not in texkey.FORMATS:
            continue
        n = texkey.level_size(fmt, r['width'], r['height'])
        if n <= len(r['bits']):
            out[fmt] = texkey.bytes_key(fmt, r['width'], r['height'], r['bits'])
    return out


def read_keylog(paths):
    """{bytes key: (format, w, h)} from XBE_KEYLOG lines"""
    out = {}
    for p in paths:
        for line in open(p, encoding='utf-8', errors='replace'):
            if 'texture key ' not in line:
                continue
            t = line.split()
            try:
                i = t.index('key')
                w, h = map(int, t[i + 4].split('x'))
                fmt = int(t[i + 6], 16)
                b = int(t[i + 8], 16)
            except (ValueError, IndexError):
                continue
            out[b] = (fmt, w, h)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('folder')
    ap.add_argument('--keylog', nargs='*', default=[])
    ap.add_argument('--learn', action='store_true', help='try every format, report which flgs map to which format')
    ap.add_argument('--inc')
    ap.add_argument('--json')
    a = ap.parse_args()

    log = read_keylog(a.keylog)
    recs = list(records(a.folder))
    print(f'{len(recs)} PIC records')

    if a.learn:
        hits = collections.Counter()
        for r in recs:
            for fmt, k in candidate_keys(r, list(texkey.FORMATS)).items():
                if k in log:
                    hits[(hex(r['flags']), hex(fmt))] += 1
        for k, v in sorted(hits.items()):
            print(k, v)
        return

    entries = {}  # bytes key -> entry
    seen_records = 0
    skipped = collections.Counter()
    for r in recs:
        fmt = FLAGS_FORMAT.get(r['flags'])
        w, h = r['width'], r['height']
        if fmt is None:
            skipped['data'] += 1
            continue
        if w < MIN_SIDE or h < MIN_SIDE:
            skipped['under 32 px'] += 1
            continue
        if fmt not in texkey.LINEAR and (w & (w - 1) or h & (h - 1)):
            skipped['not a power of two'] += 1
            continue
        if texkey.level_size(fmt, w, h) > len(r['bits']):
            skipped['short'] += 1
            continue
        seen_records += 1
        k = texkey.bytes_key(fmt, w, h, r['bits'])
        e = entries.setdefault(k, dict(key='%016x' % k, format=fmt, width=w, height=h, mips=r['mips'],
                                       name=r['name'], files=[], offset=r['offset']))
        if r['file'] not in e['files']:
            e['files'].append(r['file'])
    print(f'{seen_records} listed textures in the files, {len(entries)} unique; left out: {dict(skipped)}')
    print('by format:', dict(collections.Counter(texkey.FORMATS[e["format"]][0] for e in entries.values())))
    if log:
        found = sum(1 for k in log if k in entries)
        big = sum(1 for k, v in log.items() if v[1] >= MIN_SIDE and v[2] >= MIN_SIDE)
        print(f'keylog: {len(log)} keys, {big} of 32 px or more, {found} of those on the list')
    if a.inc:
        with open(a.inc, 'w', newline='\n') as f:
            f.write('// mechassault-recomp patch: the game\'s own textures for AI upscaling (texturedumper.cpp kAiKnown), made by\n'
                    '// tools/ai_textures/ai_textures_scan.py from the .mgf archives: %d textures, sorted bytes keys\n'
                    % len(entries))
            for k in sorted(entries):
                f.write('0x%016xull,\n' % k)
    if a.json:
        json.dump(sorted(entries.values(), key=lambda e: (e['files'][0].lower(), e['name'].lower())), open(a.json, 'w'),
                  indent=0)


if __name__ == '__main__':
    main()
