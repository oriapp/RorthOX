#!/usr/bin/env python3
"""Disk images for fat-directory-grow.sh: directories that fill up, and what is read back from them.

  dir-grow-fixtures.py <out dir> <program.elf>     (needs mkfs.fat from dosfstools and mcopy from mtools)

Every directory record is packed here, byte by byte, or made by mkfs.fat and mtools. None of it comes
from the kernel code under test.

Writes into <out dir>:
  base1.img base4.img base128.img
        16 MiB / 16 MiB / 270 MiB FAT16 images with 512-byte, 2 KiB and 64 KiB clusters (mkfs.fat -a,
        so the 64 KiB-cluster root keeps its 512 entries). The root has KEEP1 (cluster 3), KEEP2
        (cluster 5) and DIR, a directory of clusters 2 then 6, completely full: '.', '..' and then
        records F0000002, F0000003 ... Clusters 4 and 7 are free and hold 0xEE bytes: growing DIR
        takes them, and the cluster before it in the data area is not DIR's, so physical
        adjacency does not help. KEEP1 and KEEP2 start with 'X'.
  lookup512.img
        512-byte clusters, two directories in clusters that are not in ascending order. TOP has 4,096
        clusters, 65,536 slots (the most the kernel reads): '.', '..', F0000002 ... and TARGET.TXT
        (a line of text) in its last slot. OVER has 4,097 clusters: the same records, TARGET.TXT in
        slot 65,536 again and the 0x00 end mark in slot 65,537.
  leak.img
        a 16 MiB image with 2 KiB clusters, the program copied by mtools into the root and into
        three directories: DIR, two full clusters, in which mtools had to add a third cluster to
        make room (so a directory grown by another implementation), and BIG, 1,024 clusters
        (2 MiB, 65,536 slots) full except the last slot, which mtools filled, and OVER, 1,025 clusters,
        the last of them empty, which mtools filled; BLANK.ELF and SHELL.ELF in the root too.
  fsck.txt   image and cluster count, one per line, tab-separated, for the images fsck.fat must find clean
  sizes.txt  the program's size in bytes
"""
import os
import shutil
import struct
import subprocess
import sys


def fail(msg):
    print('dir-grow-fixtures: ' + msg, file=sys.stderr)
    sys.exit(1)


def run(*cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        fail('%s failed: %s%s' % (' '.join(cmd), r.stdout.strip(), r.stderr.strip()))
    return r.stdout


def entry(name, attr=0x20, cluster=0, size=0):
    r = bytearray(name.encode('ascii').ljust(11, b' ') + bytes([attr]) + bytes(20))
    struct.pack_into('<H', r, 26, cluster)
    struct.pack_into('<I', r, 28, size)
    return bytes(r)


class Image:
    """A FAT16 image held in memory, packed by hand."""

    def __init__(self, path, size, sectors_per_cluster):
        with open(path, 'wb') as f:
            f.truncate(size)
        run('mkfs.fat', '-a', '-F', '16', '-s', str(sectors_per_cluster), '-r', '512', '-n', 'RORTHOX', path)
        self.path = path
        self.data = bytearray(open(path, 'rb').read())
        d = self.data
        self.reserved = struct.unpack_from('<H', d, 14)[0]
        self.fat_sectors = struct.unpack_from('<H', d, 22)[0]
        self.spc = d[13]
        self.cb = self.spc * 512
        self.root = (self.reserved + 2 * self.fat_sectors) * 512
        self.root_entries = struct.unpack_from('<H', d, 17)[0]
        self.start = self.root + self.root_entries * 32
        total = struct.unpack_from('<H', d, 19)[0] or struct.unpack_from('<I', d, 32)[0]
        self.clusters = (total - self.start // 512) // self.spc

    def fat(self, cluster, value):
        for copy in range(2):
            struct.pack_into('<H', self.data, (self.reserved + copy * self.fat_sectors) * 512 + cluster * 2, value)

    def at(self, cluster):
        return self.start + (cluster - 2) * self.cb

    def chain(self, clusters):
        for a, b in zip(clusters, clusters[1:] + [0xFFFF]):
            self.fat(a, b)

    def root_put(self, index, record):
        self.data[self.root + index * 32:self.root + index * 32 + 32] = record

    def fill(self, clusters, first=0, count=None):
        """Records '.', '..' then F0000002... through the clusters (slots first..count-1 of the chain)."""
        per = self.cb // 32
        count = count if count is not None else per * len(clusters)
        for slot in range(first, count):
            if slot == 0:
                record = entry('.', 0x10, clusters[0])
            elif slot == 1:
                record = entry('..', 0x10, 0)
            else:
                record = entry('F%07d' % slot)
            pos = self.at(clusters[slot // per]) + (slot % per) * 32
            self.data[pos:pos + 32] = record

    def save(self, name=None):
        # Sparse: a block of zeros is a hole, so the 64 KiB-cluster image costs what it holds.
        with open(name or self.path, 'wb') as f:
            block = 1 << 20
            for at in range(0, len(self.data), block):
                chunk = self.data[at:at + block]
                if chunk.count(0) != len(chunk):
                    f.seek(at)
                    f.write(chunk)
            f.truncate(len(self.data))


def base(out, spc, size):
    img = Image(os.path.join(out, 'base%d.img' % spc), size, spc)
    cb = img.cb
    img.chain([2, 6])
    for c in (3, 5):
        img.fat(c, 0xFFFF)
    img.root_put(1, entry('DIR', 0x10, 2))
    img.root_put(2, entry('KEEP1', 0x20, 3, 1))
    img.root_put(3, entry('KEEP2', 0x20, 5, 1))
    # Poison the free clusters too: an extension must initialize every sector it takes.
    img.data[img.at(2):img.at(2) + 8 * cb] = b'\xee' * (8 * cb)
    for c in (3, 5):
        img.data[img.at(c):img.at(c) + cb] = b'X' + bytes(cb - 1)
    img.fill([2, 6])
    img.save()
    return img


def scrambled(first, total):
    """total clusters from <first> on in an order that is not ascending (stride 7 is coprime with 4096 and 4097)."""
    order = [first + (i * 7) % total for i in range(total)]
    if sorted(order) != list(range(first, first + total)):
        fail('lookup512: bad cluster order')
    return order


def lookup512(out):
    img = Image(os.path.join(out, 'lookup512.img'), 16 * 1024 * 1024, 1)
    per = 16
    # TOP: 4,096 clusters = 65,536 slots, the largest directory; TARGET.TXT is its last slot.
    top = scrambled(2, 4096)
    img.chain(top)
    img.root_put(1, entry('TOP', 0x10, top[0]))
    img.fill(top, 0, per * len(top))
    # OVER: one cluster more; slot 65,537 is the end mark, so everything before it is the same.
    over = scrambled(4098, 4097)
    img.chain(over)
    img.root_put(2, entry('OVER', 0x10, over[0]))
    img.fill(over, 0, per * 4096)
    for first, directory, cluster, text in ((top, 'TOP', 8300, b'target line\n'), (over, 'OVER', 8301, b'over line\n')):
        slot = 65535
        pos = img.at(first[slot // per]) + (slot % per) * 32
        img.data[pos:pos + 32] = entry('TARGET  TXT', 0x20, cluster, len(text))
        img.fat(cluster, 0xFFFF)
        img.data[img.at(cluster):img.at(cluster) + len(text)] = text
    img.save()
    return img


def leak(out, program):
    img = Image(os.path.join(out, 'leak.img'), 16 * 1024 * 1024, 4)
    # DIR: two full clusters, then mtools has to add one.
    img.chain([2, 6])
    img.root_put(1, entry('DIR', 0x10, 2))
    img.fill([2, 6])
    # BIG: 1,024 clusters, the last slot left free.
    big = list(range(10, 10 + 1024))
    img.chain(big)
    img.root_put(2, entry('BIG', 0x10, 10))
    img.fill(big, 0, 1024 * 32 - 1)
    # OVER: 1,025 clusters, the last one empty.
    over = list(range(1100, 1100 + 1025))
    img.chain(over)
    img.root_put(3, entry('OVER', 0x10, 1100))
    img.fill(over, 0, 1024 * 32)
    img.save()
    for target in ('DIR/BLANK.ELF', 'BIG/BLANK.ELF', 'OVER/BLANK.ELF', 'BLANK.ELF', 'SHELL.ELF'):
        run('mcopy', '-i', img.path, program, '::' + target)
    data = open(img.path, 'rb').read()

    def chain_length(first):
        n, c = 0, first
        while c < 0xFFF8:
            n += 1
            c = struct.unpack_from('<H', data, (img.reserved * 512) + c * 2)[0]
            if n > 5000:
                break
        return n
    # Prove the fixture is what it says.
    got = (chain_length(2), chain_length(10), chain_length(1100))
    if got != (3, 1024, 1025):
        fail('leak.img: DIR, BIG and OVER have %s clusters, expected (3, 1024, 1025)' % (got,))
    return img


def main(out, program):
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    os.environ['LC_ALL'] = 'C'
    lines = []
    for spc, size in ((1, 16 * 1024 * 1024), (4, 16 * 1024 * 1024), (128, 270 * 1024 * 1024)):
        img = base(out, spc, size)
        lines.append('base%d.img\t%d\n' % (spc, img.clusters))
        print('base%d.img: %d clusters of %d bytes' % (spc, img.clusters, img.cb))
    img = lookup512(out)
    lines.append('lookup512.img\t%d\n' % img.clusters)
    print('lookup512.img: %d clusters' % img.clusters)
    img = leak(out, program)
    lines.append('leak.img\t%d\n' % img.clusters)
    print('leak.img: %d clusters of %d bytes' % (img.clusters, img.cb))
    with open(os.path.join(out, 'fsck.txt'), 'w') as f:
        f.writelines(lines)
    with open(os.path.join(out, 'sizes.txt'), 'w') as f:
        f.write('%d\n' % os.path.getsize(program))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        fail('usage: dir-grow-fixtures.py <out dir> <program.elf>')
    main(sys.argv[1], sys.argv[2])
