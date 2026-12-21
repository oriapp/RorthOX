#!/usr/bin/env python3
"""Lists a FAT image with mtools only (no kernel code), for fat-random.sh.

  fat-random-tree.py list <image> <out>        write the listing of the image (the format of the host driver's lists)
  fat-random-tree.py compare <image> <expected> exit 1 unless the image's listing equals <expected>
  fat-random-tree.py clusters <image>          print the number of data clusters the BPB describes
  fat-random-tree.py foreign <image>           add a file to the root that another implementation could have
                                               written (long name Quarte~1.txt, alias ZZZZZZ~7.TXT)

One line per object, tab separated, parents before children:
  D  /path  ALIAS  ro|rw
  F  /path  size  fnv64-hex  ALIAS  ro|rw
Paths use the long name (the short one where there is none); ALIAS is what mdir shows as the short name.
The FNV-1a 64 hash covers the bytes mtype reads from the file.
"""
import os
import re
import struct
import subprocess
import sys

ENV = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C')


def run(*cmd, binary=False, tolerate=None):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV)
    if r.returncode != 0 and tolerate and tolerate in r.stderr.decode(errors='replace'):
        return b'' if binary else ''   # mattrib says so about a root with nothing in it
    if r.returncode != 0:
        print('fat-random-tree: %s failed: %s' % (' '.join(cmd), r.stderr.decode(errors='replace').strip()), file=sys.stderr)
        sys.exit(2)
    return r.stdout if binary else r.stdout.decode('latin-1')


def fnv(data):
    h = 14695981039346656037
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


LINE = re.compile(r'^(.{8}) (.{3})\s+(<DIR>|\d+)\s+(\d{4}-\d\d-\d\d)\s+(\d{1,2}:\d\d) {1,2}(.*)$')


def listing(image):
    attrs = {}
    for line in run('mattrib', '-i', image, '-/', '::/', tolerate='not found').splitlines():
        m = re.match(r'^(.*?)\s*::(/.*)$', line)
        if m:
            attrs[m.group(2)] = 'R' in m.group(1)
    out = []
    section = None
    for line in run('mdir', '-i', image, '-/', '-a', '::/').splitlines():
        if line.startswith('Directory for ::'):
            section = line[len('Directory for ::'):].rstrip('/')
            continue
        m = LINE.match(line)
        if not m or section is None:
            continue
        base, ext, size, _, _, long_name = m.groups()
        if base.strip() in ('.', '..') and not ext.strip():
            continue
        alias = base.rstrip() + ('.' + ext.rstrip() if ext.strip() else '')
        name = long_name if long_name else alias
        path = section + '/' + name
        if size == '<DIR>':
            out.append(('D', path, alias, 'ro' if attrs.get(path) else 'rw'))
        else:
            data = run('mtype', '-i', image, '::' + re.sub(r'([\[\]*?\\])', r'\\\1', path), binary=True)
            if len(data) != int(size):
                print('fat-random-tree: %s: mdir says %s bytes, mtype gives %d' % (path, size, len(data)), file=sys.stderr)
                sys.exit(2)
            out.append(('F', path, size, '%x' % fnv(data), alias, 'ro' if attrs.get(path) else 'rw'))
    out.sort(key=lambda e: (e[1].count('/'), e[1]))
    return ''.join('\t'.join(e) + '\n' for e in out)


def add_foreign(image):
    """Put a file in the root that another implementation could have written: its long name is
    'Quarte~1.txt' but its short alias is ZZZZZZ~7.TXT, so the spelling of the alias that
    'Quarterly ...' names want is taken by a long name only."""
    d = open(image, 'rb').read(64)
    ss, spc, res, nfat, roots, tot16, _, spf = struct.unpack_from('<HBHBHHBH', d, 11)
    root = (res + nfat * spf) * ss
    name = 'Quarte~1.txt'
    alias = b'ZZZZZZ~7TXT'
    checksum = 0
    for c in alias:
        checksum = (((checksum & 1) << 7) + (checksum >> 1) + c) & 0xFF
    lfn = bytearray(32)
    lfn[0] = 0x41
    lfn[11] = 0x0F
    lfn[13] = checksum
    units = [ord(c) for c in name] + [0] + [0xFFFF] * (13 - len(name) - 1)
    for u, offset in zip(units, (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)):
        struct.pack_into('<H', lfn, offset, u)
    short = bytearray(alias + bytes([0x20]) + bytes(20))
    struct.pack_into('<H', short, 16, 0x0021)   # creation date
    struct.pack_into('<H', short, 24, 0x0021)   # last write date
    with open(image, 'r+b') as f:
        for slot in range(roots):
            f.seek(root + slot * 32)
            if f.read(1)[0] == 0:
                f.seek(root + slot * 32)
                f.write(bytes(lfn) + bytes(short))
                return
    print('fat-random-tree: no free slot in the root', file=sys.stderr)
    sys.exit(2)


def main():
    if len(sys.argv) < 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    cmd, image = sys.argv[1], sys.argv[2]
    if cmd == 'clusters':
        d = open(image, 'rb').read(64)
        ss, spc, res, nfat, roots, tot16, _, spf = struct.unpack_from('<HBHBHHBH', d, 11)
        tot = tot16 or struct.unpack_from('<I', d, 32)[0]
        data = res + nfat * spf + (roots * 32 + ss - 1) // ss
        print((tot - data) // spc)
    elif cmd == 'foreign':
        add_foreign(image)
    elif cmd == 'list':
        with open(sys.argv[3], 'w', newline='') as f:
            f.write(listing(image))
    elif cmd == 'compare':
        have = set(listing(image).splitlines())
        want = set(open(sys.argv[3], newline='').read().splitlines())
        for line in sorted(want - have):
            print('expected, not in the image: ' + line)
        for line in sorted(have - want):
            print('in the image, not expected: ' + line)
        print('compared %d objects with mtools: %d differences' % (len(want), len(want - have) + len(have - want)))
        sys.exit(1 if want != have else 0)
    else:
        print(__doc__, file=sys.stderr)
        sys.exit(2)


main()
