#!/usr/bin/env python3
"""Disk images and oracles for fat-vfat-name.sh: VFAT name encoding and alias selection.

  vfat-name-fixtures.py <out dir>     (needs mkfs.fat and mcopy from dosfstools and mtools)

Independent oracles, none of them taken from the kernel code:
  - every name in CASES is copied into a fresh image by mtools; the script reads the short
    entry back and requires the alias the rules of the FAT specification give, and (when mtools
    writes long-name entries) requires them to equal the entries this script packs by itself
    from the name, the alias and the checksum rule. mtools stores a name that is only lowercase
    8.3 (foo.txt) in the short entry with case bits and no long name; the kernel always writes
    a long name for it and keeps the case bits zero, so for that one only the alias is compared.
  - the collision, capacity and oversize images are packed here, byte by byte.

Writes into <out dir>:
  names.txt          one case per line, tab-separated: name, alias (11 characters), long name needed (0/1)
  expected-<i>.bin   the long-name entries of case i (packed here even where the kernel needs none), last piece first
  collision.img      the root holds LONGFI~1.TXT, a long name longfi~2.txt (alias OTHER.TXT), a
                     volume label LONGFI~3TXT with a long name longfi~4.txt, a short entry
                     LONGF~04.TXT, L~999999.TXT, a long name lon~5000.txt (alias OTHER2.TXT) and the
                     long name longfi~4.txt in front of a deleted short record; mkfs's own label RORTHOX stays
  cap.img            directory MAXDIR (cluster 2) of 1,024 clusters, 65,536 slots, only '.' and '..' used
  oversize.img       the same with one more cluster (65,600 slots)
  onedir.img         a directory of one empty cluster (cluster 2)
  loop.img           a directory LOOPDIR of clusters 2 and 300 (128 slots, all deleted records): the
                     two FAT entries are in different FAT sectors
  fsck.txt           image and cluster count, for the images that fsck.fat must find clean
"""
import os
import shutil
import struct
import subprocess
import sys

OFFSETS = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)   # the 13 UCS-2 units of an LFN entry
CASES = [   # name, alias, long name needed
    ('FOO.TXT', 'FOO     TXT', 0),
    ('foo.txt', 'FOO     TXT', 1),
    ('Foo.TXT', 'FOO     TXT', 1),
    ('MAKEFILE', 'MAKEFILE   ', 0),
    ('Makefile', 'MAKEFILE   ', 1),
    ('abcdefgh.xyz', 'ABCDEFGHXYZ', 1),
    ('abcdefghi.txt', 'ABCDEF~1TXT', 1),
    ('a.b.c', 'AB~1    C  ', 1),
    ('..abc', 'ABC~1      ', 1),
    ('.. .abc', 'ABC~1      ', 1),
    ('a b.c d', 'AB~1    CD ', 1),
    ('a+,;=[].txt', 'A_____~1TXT', 1),
    ('a+b,c;.txt', 'A_B_C_~1TXT', 1),
    ('a.=[]', 'A~1     ___', 1),
    ('a.b.longext', 'AB~1    LON', 1),
    ('n' * 9 + '.txt', 'NNNNNN~1TXT', 1),      # 13 characters
    ('n' * 22 + '.txt', 'NNNNNN~1TXT', 1),     # 26 characters
    ('n' * 251 + '.txt', 'NNNNNN~1TXT', 1),    # 255 characters
]


def fail(msg):
    print('vfat-name-fixtures: ' + msg, file=sys.stderr)
    sys.exit(1)


def run(*cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        fail('%s failed: %s' % (' '.join(cmd), r.stderr.strip()))
    return r.stdout


def checksum(alias):
    s = 0
    for b in alias:
        s = (((s & 1) << 7) + (s >> 1) + b) & 255
    return s


def encode(name, alias):
    """The long-name entries of a name, last piece first: ASCII as UCS-2, 0 then 0xFFFF padding."""
    units = list(name.encode('ascii'))
    count = (len(units) + 12) // 13
    units += [0] + [0xFFFF] * 12
    records = []
    for ordinal in range(count, 0, -1):
        r = bytearray(32)
        r[0] = ordinal | (0x40 if ordinal == count else 0)
        r[11] = 0x0F
        r[13] = checksum(alias)
        for off, u in zip(OFFSETS, units[(ordinal - 1) * 13:ordinal * 13]):
            struct.pack_into('<H', r, off, u)
        records.append(bytes(r))
    return b''.join(records)


def short_entry(alias, attr=0x20, cluster=0):
    r = bytearray(alias + bytes([attr]) + bytes(20))
    struct.pack_into('<H', r, 26, cluster)
    return bytes(r)


class Geometry:
    def __init__(self, data):
        self.reserved = struct.unpack_from('<H', data, 14)[0]
        self.fat_sectors = struct.unpack_from('<H', data, 22)[0]
        self.root = (self.reserved + 2 * self.fat_sectors) * 512
        self.data = self.root + 512 * 32
        total = struct.unpack_from('<H', data, 19)[0] or struct.unpack_from('<I', data, 32)[0]
        self.clusters = (total - self.data // 512) // data[13]

    def set_fat(self, data, cluster, value):
        for copy in range(2):
            struct.pack_into('<H', data, (self.reserved + copy * self.fat_sectors) * 512 + cluster * 2, value)


def main(out):
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    os.environ['LC_ALL'] = 'C'
    base = os.path.join(out, 'base.img')
    with open(base, 'wb') as f:
        f.truncate(16 * 1024 * 1024)
    run('mkfs.fat', '-F', '16', '-s', '4', '-r', '512', '-n', 'RORTHOX', base)
    payload = os.path.join(out, 'payload')
    open(payload, 'wb').close()
    lines = []
    for i, (name, alias, needs_long) in enumerate(CASES):
        img = os.path.join(out, 'case.img')
        shutil.copyfile(base, img)
        run('mcopy', '-i', img, payload, '::' + name)
        data = open(img, 'rb').read()
        g = Geometry(data)
        longs, short = [], None
        for p in range(g.root, g.root + 512 * 32, 32):
            r = data[p:p + 32]
            if r[0] == 0:
                break
            if r[11] == 0x08:
                continue
            if r[11] == 0x0F:
                longs.append(r)
            else:
                short = r
        alias_bytes = alias.encode('ascii')
        expected = encode(name, alias_bytes)
        if short is None or short[:11] != alias_bytes:
            fail('case %d %r: mtools stored the alias %r, the rules give %r' % (i, name, short and short[:11], alias_bytes))
        if longs:
            if not needs_long or b''.join(longs) != expected:
                fail('case %d %r: mtools long-name entries differ from the packed ones' % (i, name))
            print('case %d: %r alias %r, long-name entries equal the packed ones' % (i, name, alias))
        else:
            print('case %d: %r alias %r, mtools wrote no long name (case bits %#04x)' % (i, name, alias, short[12]))
        with open(os.path.join(out, 'expected-%d.bin' % i), 'wb') as f:
            f.write(expected)
        lines.append('%s\t%s\t%d\n' % (name, alias, needs_long))
    os.remove(os.path.join(out, 'case.img'))
    with open(os.path.join(out, 'names.txt'), 'w') as f:
        f.writelines(lines)

    data = bytearray(open(base, 'rb').read())
    g = Geometry(data)
    # Root: mkfs's label first, then ours. The records are packed here, not made by any tool.
    p = g.root + 32
    other = b'OTHER   TXT'
    for rec in (short_entry(b'LONGFI~1TXT'),
                encode('longfi~2.txt', other), short_entry(other),
                encode('longfi~4.txt', b'LONGFI~3TXT'), short_entry(b'LONGFI~3TXT', 0x08),
                short_entry(b'LONGF~04TXT'),
                # the largest tail a 512-slot root can hold, and a long name that carries one far above
                # the bitmap: a bit write for either needs the bound
                short_entry(b'L~999999TXT'), encode('lon~5000.txt', b'OTHER2  TXT'), short_entry(b'OTHER2  TXT')):
        data[p:p + len(rec)] = rec
        p += len(rec)
    # A long name 'longfi~4.txt' whose short record was deleted: the checksum is that of the bytes as
    # they are now, so only the deleted mark keeps the name from counting.
    deleted = bytearray(short_entry(b'LONGFI~4TXT'))
    deleted[0] = 0xE5
    data[p:p + 64] = encode('longfi~4.txt', bytes(deleted[:11])) + bytes(deleted)
    p += 64
    with open(os.path.join(out, 'collision.img'), 'wb') as f:
        f.write(data)

    # The largest directory the kernel accepts: 1,024 clusters of 64 slots = 65,536 slots.
    data = bytearray(open(base, 'rb').read())
    for c in range(2, 1026):
        g.set_fat(data, c, c + 1 if c < 1025 else 0xFFFF)
    data[g.root + 32:g.root + 64] = short_entry(b'MAXDIR     ', 0x10, 2)
    for i, (alias, cluster) in enumerate(((b'.          ', 2), (b'..         ', 0))):
        data[g.data + i * 32:g.data + (i + 1) * 32] = short_entry(alias, 0x10, cluster)
    with open(os.path.join(out, 'cap.img'), 'wb') as f:
        f.write(data)
    g.set_fat(data, 1025, 1026)
    g.set_fat(data, 1026, 0xFFFF)
    with open(os.path.join(out, 'oversize.img'), 'wb') as f:
        f.write(data)

    data = bytearray(open(base, 'rb').read())
    g.set_fat(data, 2, 0xFFFF)
    with open(os.path.join(out, 'onedir.img'), 'wb') as f:
        f.write(data)

    data = bytearray(open(base, 'rb').read())
    g.set_fat(data, 2, 300)
    g.set_fat(data, 300, 0xFFFF)
    data[g.root + 32:g.root + 64] = short_entry(b'LOOPDIR    ', 0x10, 2)
    gone = short_entry(b'GONE       ')
    gone = bytes([0xE5]) + gone[1:]
    for cluster in (2, 300):
        for i in range(64):
            at = g.data + (cluster - 2) * 2048 + i * 32
            data[at:at + 32] = gone
    with open(os.path.join(out, 'loop.img'), 'wb') as f:
        f.write(data)

    os.remove(base)
    os.remove(payload)
    with open(os.path.join(out, 'fsck.txt'), 'w') as f:
        f.write('cap.img\t%d\n' % g.clusters)
    print('fixture geometry: root at sector %d, %d clusters of 2 KiB' % (g.root // 512, g.clusters))


if __name__ == '__main__':
    if len(sys.argv) != 2:
        fail('usage: vfat-name-fixtures.py <out dir>')
    main(sys.argv[1])
