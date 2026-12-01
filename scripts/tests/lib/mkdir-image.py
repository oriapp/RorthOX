#!/usr/bin/env python3
"""Image and external checks for the mkdir (syscall 22) proof.

  mkdir-image.py make <out dir> <os.bin> <fstest.elf>
  mkdir-image.py inspect <out dir>        (after the guest ran 'fstest.elf mkdir')
  mkdir-image.py export <image> <before>  (inspect the image the host check exported)

make writes <out>/mkdir.img and before.img (same bytes) and counts.txt (one line per image for fsck.fat:
mkdir.img, small.img). small.img is a second 512-byte-cluster volume for the host check. Root: fstest.elf, KEEP.TXT,
d/ (NESTED.TXT), rodir/ (read-only, IN.TXT), full/ (every slot of its one cluster used), the label
RORTHOX, and empty fillers so that the first free root slot is 14 of a 16-slot sector (a 4-slot set
made there crosses a root sector). Every free data cluster is filled with 0xA5 bytes, so a directory
cluster that isn't zeroed shows. inspect uses mtools and raw reads only.
"""
import os
import shutil
import struct
import subprocess
import sys

ENV = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C')
LONG = 'A long directory name for mkdir'
# Created directories: path -> parent path ('' = root).
CREATED = [LONG, 'NEWDIR', 'NEWDIR/Sub dir', LONG + '/INNER', 'd/Nested in d', 'full/Grown directory', 'grow'] + \
    ['grow/D%02d' % i for i in range(62)] + ['grow/The 63rd entry']
FILE = ('NEWDIR/Sub dir/File in a new directory.txt', b'inside')
# What the host check leaves in its exported image: a growing creation, a long name and its child (with
# a file made through syscall 25 inside), a directory in d.
EXPORTED = ['full/Grown directory', LONG, LONG + '/INNER', 'd/Nested in d']
EXPORTED_FILE = LONG + '/INNER/File in a new directory.txt'


def fail(msg):
    print('mkdir-image: ' + msg, file=sys.stderr)
    sys.exit(1)


def run(*cmd, check=True):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV)
    if check and r.returncode != 0:
        fail('%s failed: %s' % (' '.join(cmd), r.stderr.decode(errors='replace').strip()))
    return r


def geometry(b):
    ss, spc, res, nf, roots, _, _, spf = struct.unpack_from('<HBHBHHBH', b, 11)
    root = (res + nf * spf) * ss
    data = root + roots * 32
    total = struct.unpack_from('<H', b, 19)[0] or struct.unpack_from('<I', b, 32)[0]
    return dict(ss=ss, spc=spc, res=res, nf=nf, spf=spf, roots=roots, root=root, data=data,
                cluster=spc * ss, clusters=(total - data // ss) // spc)


def fat(b, g, copy=0):
    start = (g['res'] + copy * g['spf']) * g['ss']
    return b[start:start + g['spf'] * g['ss']]


def entry(b, g, c, copy=0):
    return struct.unpack_from('<H', b, (g['res'] + copy * g['spf']) * g['ss'] + c * 2)[0]


def chain(b, g, first, copy=0):
    out = []
    c = first
    while 2 <= c < 0xFFF8:
        if c in out or len(out) > 70000:
            fail('loop at %d' % c)
        out.append(c)
        c = entry(b, g, c, copy)
    return out


def cluster_offset(g, c):
    return g['data'] + (c - 2) * g['cluster']


def directory_slots(b, g, first):
    if not first:
        return [g['root'] + i * 32 for i in range(g['roots'])]
    return [cluster_offset(g, c) + i for c in chain(b, g, first) for i in range(0, g['cluster'], 32)]


def lfn_checksum(alias):
    s = 0
    for x in alias:
        s = (((s & 1) << 7) + (s >> 1) + x) & 0xFF
    return s


def records(b, g, first):
    """Live records (no label, no dot entries): dict with short, name, offset, lfn offsets, bytes."""
    out = []
    run_ = []
    for o in directory_slots(b, g, first):
        r = b[o:o + 32]
        if r[0] == 0:
            break
        if r[0] == 0xE5:
            run_ = []
            continue
        if r[11] & 0x3F == 0x0F:
            run_.append(o)
            continue
        if r[11] & 0x08 or r[:11] in (b'.          ', b'..         '):
            run_ = []
            continue
        name = None
        if run_:
            units = []
            for lo in reversed(run_):
                x = b[lo:lo + 32]
                units += [struct.unpack_from('<H', x, k)[0] for k in list(range(1, 11, 2)) + list(range(14, 26, 2)) + [28, 30]]
            chars = []
            for u in units:
                if u in (0, 0xFFFF):
                    break
                chars.append(chr(u))
            name = ''.join(chars)
            if not all(b[lo + 13] == lfn_checksum(r[:11]) for lo in run_):
                name = '<bad checksum>'
        short = r[:8].decode('latin-1').rstrip() + ('.' + r[8:11].decode('latin-1').rstrip() if r[8:11].strip() else '')
        out.append(dict(short=short, name=name or short, pos=o, lfn=list(run_), raw=bytes(r)))
        run_ = []
    return out


def lookup(b, g, path):
    """(record, parent cluster) by name (long or short, any case), from raw records."""
    first = 0
    rec = None
    parent = 0
    for part in path.split('/'):
        hits = [r for r in records(b, g, first) if r['name'].lower() == part.lower() or r['short'].lower() == part.lower()]
        if len(hits) != 1:
            return None, None
        rec = hits[0]
        parent = first
        first = struct.unpack_from('<H', rec['raw'], 26)[0]
    return rec, parent


def mcopy_bytes(image, data, dest, tmp):
    with open(tmp, 'wb') as f:
        f.write(data)
    run('mcopy', '-i', image, tmp, '::' + dest)


def first_free(b, g, first):
    for i, o in enumerate(directory_slots(b, g, first)):
        if b[o] == 0:
            return i
    return None


def make(out, osbin, fstest):
    os.makedirs(out, exist_ok=True)
    image = os.path.join(out, 'mkdir.img')
    tmp = os.path.join(out, 'payload.tmp')
    shutil.copyfile(osbin, image)
    run('mcopy', '-i', image, fstest, '::fstest.elf')
    mcopy_bytes(image, b'keep', 'KEEP.TXT', tmp)
    run('mmd', '-i', image, '::d')
    mcopy_bytes(image, b'nested\n', 'd/NESTED.TXT', tmp)
    run('mmd', '-i', image, '::rodir')
    mcopy_bytes(image, b'in\n', 'rodir/IN.TXT', tmp)
    run('mattrib', '-i', image, '+r', '::rodir')
    run('mmd', '-i', image, '::full')
    b = open(image, 'rb').read()
    g = geometry(b)
    for i in range(g['cluster'] // 32 - 2):
        mcopy_bytes(image, b'', 'full/F%02d.TXT' % i, tmp)
    run('mlabel', '-i', image, '::RORTHOX')
    n = 0
    while True:
        b = open(image, 'rb').read()
        if first_free(b, g, 0) % 16 == 14:
            break
        n += 1
        mcopy_bytes(image, b'', 'FILL%04d.TXT' % n, tmp)
    os.remove(tmp)
    b = bytearray(open(image, 'rb').read())
    full, _ = lookup(b, g, 'full')
    fc = struct.unpack_from('<H', full['raw'], 26)[0]
    if len(chain(b, g, fc)) != 1 or first_free(b, g, fc) is not None:
        fail('full/ is not one full cluster')
    poisoned = 0
    for c in range(2, g['clusters'] + 2):
        if entry(b, g, c) == 0 and entry(b, g, c, 1) == 0:
            o = cluster_offset(g, c)
            if o + g['cluster'] <= len(b):
                b[o:o + g['cluster']] = b'\xA5' * g['cluster']
                poisoned += 1
    open(image, 'wb').write(b)
    shutil.copyfile(image, os.path.join(out, 'before.img'))
    small = make_small(out)
    with open(os.path.join(out, 'counts.txt'), 'w') as f:
        f.write('mkdir.img %d\n' % g['clusters'])
        f.write('small.img %d\n' % small)
    print('fixture: %d root fillers, full/ cluster %d, %d free clusters filled with 0xA5' % (n, fc, poisoned))


def make_small(out):
    """small.img: 4 MiB, 512-byte clusters (mkfs.fat). P/ is one cluster of 16 slots with 14 in use ('.', '..' and
    12 empty files), so a 21-slot name needs two growth clusters. Free clusters are filled with 0xA5. Returns the
    cluster count."""
    image = os.path.join(out, 'small.img')
    tmp = os.path.join(out, 'payload.tmp')
    with open(image, 'wb') as f:
        f.truncate(4 << 20)
    run('mkfs.fat', '-a', '-F', '16', '-s', '1', '-r', '512', '-n', 'RORTHOX', image)
    run('mmd', '-i', image, '::P')
    for i in range(12):
        mcopy_bytes(image, b'', 'P/F%02d.TXT' % i, tmp)
    os.remove(tmp)
    b = bytearray(open(image, 'rb').read())
    g = geometry(b)
    p, _ = lookup(b, g, 'P')
    pc = struct.unpack_from('<H', p['raw'], 26)[0]
    if g['cluster'] != 512 or chain(b, g, pc) != [pc] or len(directory_slots(b, g, pc)) != 16 or \
            first_free(b, g, pc) != 14:
        fail('small.img: P/ is not one cluster with 2 free slots')
    free = [c for c in range(2, g['clusters'] + 2) if entry(b, g, c) == 0 and entry(b, g, c, 1) == 0]
    if free[:3] != [pc + 1, pc + 2, pc + 3]:
        fail('small.img: the first free clusters are %s' % free[:3])
    for c in free:
        o = cluster_offset(g, c)
        if o + g['cluster'] <= len(b):
            b[o:o + g['cluster']] = b'\xA5' * g['cluster']
    open(image, 'wb').write(b)
    return g['clusters']


results = []


def ok(what, cond, detail=''):
    results.append(bool(cond))
    print(('ok   ' if cond else 'FAIL ') + what + ('' if cond else (' (%s)' % (detail,) if detail != '' else '')))


def mtype(image, path):
    r = run('mtype', '-i', image, '::' + path, check=False)
    return r.returncode, r.stdout


def check(image, before, created=CREATED, with_file=True):
    b = open(image, 'rb').read()
    a = open(before, 'rb').read()
    g = geometry(b)
    used = 0
    for path in created:
        rec, parent = lookup(b, g, path)
        if not rec:
            ok('%s: one live record' % path, False)
            continue
        r = rec['raw']
        c = struct.unpack_from('<H', r, 26)[0]
        name = path.rsplit('/', 1)[-1]
        ok('%s: attribute 0x10, size 0, high cluster 0, first cluster %d' % (path, c),
           r[11] == 0x10 and struct.unpack_from('<I', r, 28)[0] == 0 and r[20:22] == b'\0\0' and 2 <= c <= g['clusters'] + 1,
           r.hex())
        ok('%s: name %r (long-name records %d)' % (path, rec['name'], len(rec['lfn'])), rec['name'] == name and
           (len(rec['lfn']) == (len(name) + 12) // 13 if name != name.upper() or len(name) > 8 else not rec['lfn']))
        ch = chain(b, g, c)
        ch2 = chain(b, g, c, 1)
        used += len(ch)
        ok('%s: chain %s in FAT 1 and FAT 2' % (path, ch), ch == ch2 and len(ch) >= 1)
        d = cluster_offset(g, c)
        dot, dotdot = b[d:d + 32], b[d + 32:d + 64]
        for label, x, want in (('.', dot, c), ('..', dotdot, parent)):
            ok('%s: %s record: name, attribute 0x10, cluster %d, size 0, stamps of the parent record' % (path, label, want),
               x[:11] == (label.ljust(11)).encode() and x[11] == 0x10 and struct.unpack_from('<H', x, 26)[0] == want and
               x[20:22] == b'\0\0' and struct.unpack_from('<I', x, 28)[0] == 0 and x[12:20] == r[12:20] and
               x[22:26] == r[22:26], (x.hex(), r.hex()))
        slots = directory_slots(b, g, c)
        end = next((i for i, o in enumerate(slots) if b[o] == 0), None)
        tail = b''.join(b[o:o + 32] for o in slots[end:]) if end is not None else b'x'
        ok('%s: end mark at slot %s, everything after it zero (%d bytes)' % (path, end, len(tail)),
           end is not None and end >= 2 and tail == bytes(len(tail)))
    if with_file:
        fpath = with_file if isinstance(with_file, str) else FILE[0]
        rc, data = mtype(image, fpath)
        ok('mtools reads %s = %r' % (fpath, FILE[1]), rc == 0 and data == FILE[1], (rc, data[:16]))
        fdir, fname = fpath.rsplit('/', 1)
        listing = run("mdir", "-i", image, "::" + fdir, check=False).stdout.decode(errors='replace')
        ok('mdir lists the file in %s' % fdir, fname in listing, listing[-300:])
    listing = run('mdir', '-/', '-b', '-a', '-i', image, '::').stdout.decode(errors='replace')
    for path in created:
        ok('mdir -/ lists %s' % path, ('::/' + path + '/').lower() in listing.lower())
    full, _ = lookup(b, g, 'full')
    grow = [p for p in created if p.startswith('full/')]
    if grow:
        fc = struct.unpack_from('<H', full['raw'], 26)[0]
        ok('full/ grew from one cluster to two', len(chain(b, g, fc)) == 2 and len(chain(a, g, fc)) == 1)
    if 'grow' in created:
        gr, _ = lookup(b, g, 'grow')
        ok('grow/ grew from one cluster to two', len(chain(b, g, struct.unpack_from('<H', gr['raw'], 26)[0])) == 2)
        ok('grow/ holds 63 directories', len(records(b, g, struct.unpack_from('<H', gr['raw'], 26)[0])) == 63)
    rec, _ = lookup(b, g, LONG)
    if rec and 'A long directory name for mkdir' in created:
        sectors = [(o - g['root']) // 512 for o in rec['lfn'] + [rec['pos']]]
        ok('the long name\'s 4 slots cross a root sector (%s)' % sectors, len(rec['lfn']) == 3 and
           sectors[0] == sectors[1] and sectors[2] == sectors[3] and sectors[1] + 1 == sectors[2])
    for path, want in (('KEEP.TXT', b'keep'), ('rodir/IN.TXT', b'in\n'), ('d/NESTED.TXT', b'nested\n')):
        rc, data = mtype(image, path)
        ok('mtools reads %s = %r' % (path, want), rc == 0 and data == want)
    for p in ['shell.elf', 'blank.elf', 'fstest.elf']:
        ra, da = mtype(before, p)
        rb, db = mtype(image, p)
        ok('%s unchanged' % p, ra == 0 and rb == 0 and da == db and len(da) > 0)
    for path in ('SPANDIR', 'rodir/x', 'nodir', 'x', 'bad'):
        rec, _ = lookup(b, g, path)
        ok('refused name %s not made' % path, rec is None)
    ro, _ = lookup(b, g, 'rodir')
    roa, _ = lookup(a, g, 'rodir')
    ok('rodir record unchanged (read-only)', ro and roa and ro['raw'] == roa['raw'] and ro['raw'][11] & 1)
    rc = run('mlabel', '-s', '-i', image, '::', check=False).stdout.decode()
    ok('label still RORTHOX', 'RORTHOX' in rc, rc)
    ok('both FAT copies are equal', fat(b, g, 0) == fat(b, g, 1))
    free_a = sum(1 for c in range(2, g['clusters'] + 2) if entry(a, g, c) == 0)
    free_b = sum(1 for c in range(2, g['clusters'] + 2) if entry(b, g, c) == 0)
    want = used + (1 if with_file else 0) + (1 if grow else 0)
    ok('free clusters: before - %d (directories, growth, the file)' % want, free_b == free_a - want, (free_a, free_b))
    ok('boot sector and kernel area unchanged', b[:g['res'] * g['ss']] == a[:g['res'] * g['ss']])
    if not all(results):
        sys.exit(1)


def main():
    if len(sys.argv) == 5 and sys.argv[1] == 'make':
        make(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 3 and sys.argv[1] == 'inspect':
        check(os.path.join(sys.argv[2], 'mkdir.img'), os.path.join(sys.argv[2], 'before.img'))
    elif len(sys.argv) == 4 and sys.argv[1] == 'export':
        check(sys.argv[2], sys.argv[3], EXPORTED, with_file=EXPORTED_FILE)
    else:
        fail('usage: make <out> <os.bin> <fstest.elf> | inspect <out> | export <image> <before>')


main()
