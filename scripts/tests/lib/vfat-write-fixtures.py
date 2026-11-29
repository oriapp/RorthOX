#!/usr/bin/env python3
"""Disk images for fat-vfat-write.sh: where new long-name files go, and the bytes they must have.

  vfat-write-fixtures.py <out dir>     (needs mkfs.fat from dosfstools and mtools)

Every record is made by mkfs.fat and mtools or packed here, byte by byte. None of it comes from the
kernel code under test.

Writes into <out dir>:
  empty.img      16 MiB, 512-byte clusters, label RORTHOX, an empty root except Parent (with EXIST.TXT,
                 "old content"), 'Broken name.txt' and 'Foreign name.txt' (both "old content")
  damaged.img    empty.img with the long name of BROKEN~1.TXT damaged (checksum off by one) and the long
                 name of FOREIG~1.TXT holding a valid non-ASCII character (U+00E9): the alias reads, but
                 the long-name set is not one the kernel can use
  readonly.img   empty.img with Parent read-only
  grow1.img grow4.img
                 the 512-byte and 2 KiB cluster images of dir-grow-fixtures.py: DIR is a full directory of
                 two clusters (2, 6), the free clusters are 4 and 7 (4 only is needed with 2 KiB clusters)
  expected.bin   the 251-unit long-name records (20 x 32 bytes) of 'nnn...n.txt' (251 n) with the alias
                 NNNNNN~1.TXT; expected-growth.bin the same for 247 n. Both equal what mtools writes for
                 these names (asserted here against a real mcopy)
  legacy.txt     the result codes the legacy open must keep giving (see fat-vfat-write.c "legacy")
  fsck.txt       image and cluster count, tab-separated, for the images fsck.fat must find clean
"""
import importlib.util
import os
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OFFSETS = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)   # the 13 UCS-2 units of an LFN entry


def fail(msg):
    print('vfat-write-fixtures: ' + msg, file=sys.stderr)
    sys.exit(1)


def run(*cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        fail('%s failed: %s%s' % (' '.join(cmd), r.stdout.strip(), r.stderr.strip()))
    return r.stdout


def encode(name, alias):
    """The long-name records of <name> for the 11-byte <alias>, last part first (the order on disk)."""
    checksum = 0
    for c in alias:
        checksum = (((checksum & 1) << 7) + (checksum >> 1) + c) & 255
    count = (len(name) + 12) // 13
    units = list(name.encode()) + [0] + [65535] * 12
    result = b''
    for ordinal in range(count, 0, -1):
        r = bytearray(32)
        r[0] = ordinal | (64 if ordinal == count else 0)
        r[11] = 15
        r[13] = checksum
        for pos, unit in zip(OFFSETS, units[(ordinal - 1) * 13:ordinal * 13]):
            struct.pack_into('<H', r, pos, unit)
        result += bytes(r)
    return result


def root_of(data):
    return (struct.unpack_from('<H', data, 14)[0] + 2 * struct.unpack_from('<H', data, 22)[0]) * 512


def main(out):
    os.environ['LC_ALL'] = 'C'
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    spec = importlib.util.spec_from_file_location('dir_grow_fixtures', os.path.join(HERE, 'dir-grow-fixtures.py'))
    grow = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(grow)
    lines = []
    for spc in (1, 4):
        img = grow.base(out, spc, 16 * 1024 * 1024)
        os.rename(os.path.join(out, 'base%d.img' % spc), os.path.join(out, 'grow%d.img' % spc))
        lines.append('grow%d.img\t%d\n' % (spc, img.clusters))
    empty = os.path.join(out, 'empty.img')
    with open(empty, 'wb') as f:
        f.truncate(16 * 1024 * 1024)
    run('mkfs.fat', '-a', '-F', '16', '-s', '1', '-r', '512', '-n', 'RORTHOX', empty)
    payload = os.path.join(out, 'payload')
    with open(payload, 'wb') as f:
        f.write(b'old content')
    run('mmd', '-i', empty, '::Parent')
    run('mcopy', '-i', empty, payload, '::Parent/EXIST.TXT')
    for name in ('Broken name.txt', 'Foreign name.txt'):
        run('mcopy', '-i', empty, payload, '::' + name)
    data = open(empty, 'rb').read()
    root = root_of(data)
    total = struct.unpack_from('<H', data, 19)[0] or struct.unpack_from('<I', data, 32)[0]
    clusters = (total - root // 512 - struct.unpack_from('<H', data, 17)[0] * 32 // 512) // data[13]
    lines.append('empty.img\t%d\n' % clusters)
    for tag in ('damaged', 'readonly'):
        image = bytearray(data)
        hits = 0
        for p in range(root, root + 512 * 32, 32):
            alias = bytes(image[p:p + 11])
            if tag == 'damaged' and alias == b'BROKEN~1TXT':
                image[p - 32 + 13] ^= 1
                hits += 1
            if tag == 'damaged' and alias == b'FOREIG~1TXT':
                struct.pack_into('<H', image, p - 32 + 1, 0xE9)
                hits += 1
            if tag == 'readonly' and alias == b'PARENT     ':
                image[p + 11] |= 1
                hits += 1
        if hits != (2 if tag == 'damaged' else 1):
            fail('%s: found %d records to change' % (tag, hits))
        with open(os.path.join(out, tag + '.img'), 'wb') as f:
            f.write(image)
    lines.append('readonly.img\t%d\n' % clusters)
    # The records the kernel must write, and proof that they are the ones mtools writes.
    alias = b'NNNNNN~1TXT'
    for tag, count in (('expected.bin', 251), ('expected-growth.bin', 247)):
        name = 'n' * count + '.txt'
        records = encode(name, alias)
        with open(os.path.join(out, tag), 'wb') as f:
            f.write(records)
        reference = os.path.join(out, 'reference.img')
        shutil.copyfile(empty, reference)
        run('mcopy', '-i', reference, payload, '::' + name)
        ref = open(reference, 'rb').read()
        p = next((p for p in range(root, root + 512 * 32, 32) if ref[p:p + 11] == alias), None)
        if p is None or ref[p - len(records):p] != records:
            fail('the packed long-name records of %d characters differ from the ones mtools writes' % len(name))
        os.remove(reference)
    with open(os.path.join(out, 'fsck.txt'), 'w') as f:
        f.writelines(lines)
    for line in lines:
        print(line.split('\t')[0] + ': ready')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        fail('usage: vfat-write-fixtures.py <out dir>')
    main(sys.argv[1])
