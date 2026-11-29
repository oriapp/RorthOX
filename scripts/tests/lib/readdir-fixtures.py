#!/usr/bin/env python3
"""Disk images and expected listings for file-readdir.sh.

  readdir-fixtures.py <out dir> <os.bin> <fstest.elf>     (from the repository root, after 'make all')

readdir.img   a copy of os.bin with fstest.elf, 'Long root.txt' and the directory ldir, all
              written by mtools: in ldir a short name, a deleted entry, a hidden long name, a
              long name and a system file (the root keeps its volume label, ldir its '.' and '..').
perf.img      mkfs.fat with 512-byte clusters and the directory DIR, grown to 80 clusters that
              lie 257 clusters apart (each in its own FAT sector) and hold 1,278 entries.

Expected listings (root.txt, ldir.txt): one line per entry, as fstest.elf and the host check
print them: "entry <next cursor> <size> <attributes> <name> | <short name>". Names, sizes and
short names come from mdir, the attribute bits from mattrib (and <DIR> from mdir); the next
cursor is the raw slot index of the entry's short record plus one, found here by reading the
directory's 32-byte records. counts.txt: <image> <clusters> for the fsck.fat check.
"""
import os
import re
import shutil
import struct
import subprocess
import sys

DATA = {'Long root.txt': b'ROOT', 'short.txt': b'DATA', 'gone.txt': b'GONE!',
        'Hidden long name.txt': b'hidden!', 'Long child.txt': b'child', 'SYS.DAT': b'sys'}
ATTR = {'R': 0x01, 'H': 0x02, 'S': 0x04, 'A': 0x20}


def fail(msg):
    print('readdir-fixtures: ' + msg, file=sys.stderr)
    sys.exit(1)


def run(*cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                       env=dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C'))
    if r.returncode != 0:
        fail('%s failed: %s' % (' '.join(cmd), r.stderr.strip()))
    return r.stdout


def bpb(data):
    ss, spc, res, nf, roots, _, _, spf = struct.unpack_from('<HBHBHHBH', data, 11)
    root = res + nf * spf
    first_data = root + roots * 32 // ss
    total = struct.unpack_from('<H', data, 19)[0] or struct.unpack_from('<I', data, 32)[0]
    return dict(ss=ss, spc=spc, res=res, spf=spf, roots=roots, root=root, data=first_data,
                clusters=(total - first_data) // spc)


def records(data, dirname):
    """The raw 32-byte records of the root or of a directory in the root (first cluster chain)."""
    g = bpb(data)
    root = data[g['root'] * g['ss']:(g['root'] * g['ss']) + g['roots'] * 32]
    if dirname is None:
        return root
    for i in range(0, len(root), 32):
        rec = root[i:i + 32]
        if rec[11] & 0x10 and rec[11] != 0x0F and rec[0] != 0xE5 and rec[:11].rstrip() == dirname.upper().encode():
            cluster, out = struct.unpack_from('<H', rec, 26)[0], b''
            while cluster < 0xFFF8:
                at = (g['data'] + (cluster - 2) * g['spc']) * g['ss']
                out += data[at:at + g['spc'] * g['ss']]
                cluster = struct.unpack_from('<H', data, g['res'] * g['ss'] + cluster * 2)[0]
            return out
    fail('no directory ' + dirname)


def listing(img, dirname):
    """Expected lines for '::' or '::<dirname>', in slot order."""
    target = '::' if dirname is None else '::' + dirname
    attrs = {}
    for line in run('mattrib', '-i', img, target + '/*').splitlines():
        flags, path = line[:line.index('::')], line[line.index('::'):].strip()
        attrs[path.rsplit('/', 1)[-1]] = sum(v for k, v in ATTR.items() if k in flags)
    raw = records(open(img, 'rb').read(), dirname)
    out = []
    for line in run('mdir', '-a', '-i', img, target).splitlines():
        m = re.match(r'^(\S.{7}) (.{3}) +(<DIR>|\d+) +\d{4}-\d\d-\d\d +\d+:\d\d ?(.*)$', line)
        if not m or m.group(1).strip() in ('.', '..'):
            continue
        base, ext = m.group(1).strip(), m.group(2).strip()
        alias = base + ('.' + ext if ext else '')
        name = m.group(4).strip() or alias
        is_dir = m.group(3) == '<DIR>'
        key = (base.upper().ljust(8) + ext.upper().ljust(3)).encode()
        slots = [i // 32 for i in range(0, len(raw), 32) if raw[i:i + 11] == key and raw[i + 11] != 0x0F]
        if len(slots) != 1:
            fail('short record of %s found %d times' % (alias, len(slots)))
        attr = attrs[name] | (0x10 if is_dir else 0)
        out.append((slots[0] + 1, 'entry %d %d %d %s | %s' % (slots[0] + 1, 0 if is_dir else int(m.group(3)), attr, name, alias)))
    return [line for _, line in sorted(out)]


def readdir_image(out, osbin, fstest):
    img = os.path.join(out, 'readdir.img')
    shutil.copyfile(osbin, img)
    for name, data in DATA.items():
        with open(os.path.join(out, 'payload'), 'wb') as f:
            f.write(data)
        if name == 'Long root.txt':
            run('mcopy', '-i', img, fstest, '::fstest.elf')
            run('mcopy', '-i', img, os.path.join(out, 'payload'), '::' + name)
            run('mmd', '-i', img, '::ldir')
        else:
            run('mcopy', '-i', img, os.path.join(out, 'payload'), '::ldir/' + name)
    run('mdel', '-i', img, '::ldir/gone.txt')
    run('mattrib', '-i', img, '+h', '::ldir/Hidden long name.txt')
    run('mattrib', '-i', img, '+s', '::ldir/SYS.DAT')
    if run('mlabel', '-i', img, '-s', '::').split()[-1] != 'RORTHOX':
        fail('readdir.img has no volume label RORTHOX')
    raw = records(open(img, 'rb').read(), 'ldir')
    if not any(raw[i] == 0xE5 and raw[i + 11] != 0x0F for i in range(0, 32 * 8, 32)):
        fail('no deleted record among the first entries of ldir')
    for name, dirname in (('root.txt', None), ('ldir.txt', 'ldir')):
        with open(os.path.join(out, name), 'w') as f:
            f.write('\n'.join(listing(img, dirname)) + '\n')
    return img


def perf_image(out):
    """DIR with 80 clusters (16 records each), 257 clusters apart: 1,278 entries after . and .."""
    img = os.path.join(out, 'perf.img')
    with open(img, 'wb') as f:
        f.truncate(16 * 1024 * 1024)
    run('mkfs.fat', '-F', '16', '-s', '1', '-r', '512', '-R', '200', '-n', 'RORTHOX', img)
    run('mmd', '-i', img, '::DIR')
    data = bytearray(open(img, 'rb').read())
    g = bpb(data)
    start = g['data'] * g['ss']
    if struct.unpack_from('<H', records(bytes(data), 'DIR'), 26)[0] != 2:
        fail('DIR does not start at cluster 2')
    dots = bytes(data[start:start + 64])
    clusters = [2 + 257 * i for i in range(80)]
    for ci, c in enumerate(clusters):
        for fat in range(2):
            struct.pack_into('<H', data, (g['res'] + fat * g['spf']) * g['ss'] + c * 2,
                             clusters[ci + 1] if ci + 1 < len(clusters) else 0xFFFF)
        for slot in range(16):
            rec = bytearray(32)
            rec[:11] = ('F%07d   ' % (ci * 16 + slot)).encode()
            rec[11] = 0x20
            at = start + (c - 2) * g['ss'] + slot * 32
            data[at:at + 32] = rec
    data[start:start + 64] = dots
    open(img, 'wb').write(data)
    return img


def main():
    if len(sys.argv) != 4:
        fail('usage: readdir-fixtures.py <out dir> <os.bin> <fstest.elf>')
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    images = [readdir_image(out, sys.argv[2], sys.argv[3]), perf_image(out)]
    with open(os.path.join(out, 'counts.txt'), 'w') as f:
        for img in images:
            f.write('%s %d\n' % (os.path.basename(img), bpb(open(img, 'rb').read())['clusters']))
    print('readdir-fixtures: done')


main()
