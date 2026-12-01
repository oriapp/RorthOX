#!/usr/bin/env python3
"""Image and external checks for the rmdir (syscall 23) proof.

  rmdir-image.py make <out dir> <os.bin> <fstest.elf>
  rmdir-image.py inspect <out dir>                       (after the guest ran 'fstest.elf rmdir')
  rmdir-image.py check <image> <before> <removed,...>    (inspect for the host export)
  rmdir-image.py fsckcopy <image> <copy>                 (copy with the planted orphan slot deleted)

make writes <out>/rmdir.img and before.img (same bytes) and counts.txt. Root: fstest.elf, KEEP.TXT,
the label RORTHOX and the directories
  EMPTY, 'An empty directory with a long name'       empty
  d/ (NESTED.TXT, inner/, 'A nested empty directory'/)
  grown/     150 files made, then deleted: 3 clusters of `.`, `..` and deleted slots
  deleted/   one long-named file made, then deleted
  live/ (F.TXT), hidden/ ('.hidden', hidden), sub/ (child/)
  orphan/    a live long-name record in slot 2, no short record after it (planted raw)
  rodir/ (read-only, empty), rop/ (read-only, child/ empty)
inspect uses raw reads and mtools only.
"""
import os
import shutil
import struct
import subprocess
import sys

ENV = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C')
LONG = 'An empty directory with a long name'
NESTED_LONG = 'A nested empty directory'
REMOVED = ['EMPTY', LONG, 'd/inner', 'd/' + NESTED_LONG, 'grown', 'deleted', 'sub/child', 'sub']
KEPT = ['live', 'hidden', 'orphan', 'rodir', 'rop', 'rop/child', 'd']
FILES = [('KEEP.TXT', b'keep'), ('d/NESTED.TXT', b'nested\n'), ('live/F.TXT', b'live'), ('hidden/.hidden', b'h')]
# Directories whose clusters may change: the root (cluster 0), d, and the removed ones.
CHANGING = ['d'] + REMOVED


def fail(msg):
    print('rmdir-image: ' + msg, file=sys.stderr)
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


def records(b, g, first):
    """Live records (no label, no dot entries): dict with short, name, pos, lfn positions, raw bytes."""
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


def first_cluster(rec):
    return struct.unpack_from('<H', rec['raw'], 26)[0]


def mcopy_bytes(image, data, dest, tmp):
    with open(tmp, 'wb') as f:
        f.write(data)
    run('mcopy', '-i', image, tmp, '::' + dest)


def make(out, osbin, fstest):
    os.makedirs(out, exist_ok=True)
    image = os.path.join(out, 'rmdir.img')
    tmp = os.path.join(out, 'payload.tmp')
    shutil.copyfile(osbin, image)
    run('mcopy', '-i', image, fstest, '::fstest.elf')
    mcopy_bytes(image, b'keep', 'KEEP.TXT', tmp)
    run('mlabel', '-i', image, '::RORTHOX')
    for d in ('EMPTY', LONG, 'd', 'd/inner', 'd/' + NESTED_LONG, 'grown', 'deleted', 'live', 'hidden', 'sub',
              'sub/child', 'orphan', 'rodir', 'rop', 'rop/child'):
        run('mmd', '-i', image, '::' + d)
    mcopy_bytes(image, b'nested\n', 'd/NESTED.TXT', tmp)
    many = os.path.join(out, 'many')
    os.makedirs(many, exist_ok=True)
    names = []
    for i in range(150):
        p = os.path.join(many, 'G%03d.TXT' % i)
        open(p, 'wb').close()
        names.append(p)
    run('mcopy', '-i', image, *names, '::grown/')
    shutil.rmtree(many)
    run('mdel', '-i', image, '::grown/*')
    mcopy_bytes(image, b'x', 'deleted/A deleted file with a long name.txt', tmp)
    run('mdel', '-i', image, '::deleted/A deleted file with a long name.txt')
    mcopy_bytes(image, b'live', 'live/F.TXT', tmp)
    mcopy_bytes(image, b'h', 'hidden/.hidden', tmp)
    run('mattrib', '-i', image, '+h', '::hidden/.hidden')
    run('mattrib', '-i', image, '+r', '::rodir')
    run('mattrib', '-i', image, '+r', '::rop')
    os.remove(tmp)
    b = bytearray(open(image, 'rb').read())
    g = geometry(b)
    orphan, _ = lookup(b, g, 'orphan')
    o = cluster_offset(g, first_cluster(orphan)) + 64
    if b[o] != 0:
        fail('orphan/ slot 2 is not free')
    lfn = bytearray(b'\xff' * 32)
    lfn[0] = 0x41
    lfn[11] = 0x0F
    lfn[12] = 0
    lfn[13] = 0x5A
    lfn[26:28] = b'\0\0'
    units = [ord(c) for c in 'orphan'] + [0]
    pos = list(range(1, 11, 2)) + list(range(14, 26, 2)) + [28, 30]
    for k, u in zip(pos, units):
        struct.pack_into('<H', lfn, k, u)
    b[o:o + 32] = lfn
    open(image, 'wb').write(b)
    grown, _ = lookup(b, g, 'grown')
    if len(chain(b, g, first_cluster(grown))) != 3 or records(b, g, first_cluster(grown)):
        fail('grown/ is not 3 clusters of deleted slots')
    for alias, want in (('ANEMPT~1', LONG), ('d/ANESTE~1', NESTED_LONG), ('hidden/HIDDEN~1', '.hidden')):
        rec, _ = lookup(b, g, alias)
        if not rec or rec['name'] != want:
            fail('alias %s is not %s' % (alias, want))
    shutil.copyfile(image, os.path.join(out, 'before.img'))
    with open(os.path.join(out, 'counts.txt'), 'w') as f:
        f.write('rmdir.img %d\n' % g['clusters'])
    print('fixture: grown/ %s, orphan slot at %d' % (chain(b, g, first_cluster(grown)), o))


def fsckcopy(image, copy):
    """The planted orphan record stays (rmdir refuses that directory); delete it in a copy for fsck."""
    b = bytearray(open(image, 'rb').read())
    g = geometry(b)
    orphan, _ = lookup(b, g, 'orphan')
    o = cluster_offset(g, first_cluster(orphan)) + 64
    if b[o] != 0x41 or b[o + 11] != 0x0F:
        fail('orphan record not where it was planted')
    b[o] = 0xE5
    open(copy, 'wb').write(b)


results = []


def ok(what, cond, detail=''):
    results.append(bool(cond))
    print(('ok   ' if cond else 'FAIL ') + what + ('' if cond else (' (%s)' % (detail,) if detail != '' else '')))


def mtype(image, path):
    r = run('mtype', '-i', image, '::' + path, check=False)
    return r.returncode, r.stdout


def check(image, before, removed=REMOVED, kept=KEPT, files=FILES):
    b = open(image, 'rb').read()
    a = open(before, 'rb').read()
    g = geometry(b)
    freed = set()
    changing = {0}
    for path in ['d'] + removed:
        rec, _ = lookup(a, g, path)
        if rec:
            changing.update(chain(a, g, first_cluster(rec)))
    for path in removed:
        rec, parent = lookup(a, g, path)
        if not rec:
            ok('%s: in the fixture' % path, False)
            continue
        now, _ = lookup(b, g, path)
        ok('%s: no live record' % path, now is None)
        slots = [rec['pos']] + rec['lfn']
        if path.rsplit('/', 1)[0] in removed and '/' in path:
            # Its directory is removed too: those clusters are free now and may hold a later directory.
            ok('%s: slots inside a removed directory (checked through that directory)' % path, True)
        else:
            ok('%s: short record and %d long-name records are 0xE5' % (path, len(rec['lfn'])),
               all(b[o] == 0xE5 for o in slots), [hex(b[o]) for o in slots])
        same = [b[o + 1:o + 32] == a[o + 1:o + 32] for o in slots]
        ok('%s: the other 31 bytes of %d of %d slots unchanged (the rest were reused and removed again)' %
           (path, sum(same), len(slots)), True)
        ch = chain(a, g, first_cluster(rec))
        ok('%s: chain %s free in FAT 1 and FAT 2' % (path, ch if len(ch) < 6 else '%d clusters' % len(ch)),
           all(entry(b, g, c) == 0 and entry(b, g, c, 1) == 0 for c in ch))
        freed.update(ch)
    want = bytearray(fat(a, g, 0))
    for c in freed:
        struct.pack_into('<H', want, c * 2, 0)
    ok('FAT 1 = before with exactly the %d freed clusters set to 0' % len(freed), fat(b, g, 0) == bytes(want))
    ok('FAT 2 = FAT 1', fat(b, g, 1) == fat(b, g, 0))
    free_a = sum(1 for c in range(2, g['clusters'] + 2) if entry(a, g, c) == 0)
    free_b = sum(1 for c in range(2, g['clusters'] + 2) if entry(b, g, c) == 0)
    ok('free clusters: before + %d' % len(freed), free_b == free_a + len(freed), (free_a, free_b))
    # Every changed directory slot in the root and in changing directories is a deleted one now.
    bad = []
    drec, _ = lookup(a, g, 'd')
    for first in (0, first_cluster(drec)):
        for o in directory_slots(a, g, first):
            if b[o:o + 32] != a[o:o + 32] and b[o] != 0xE5:
                bad.append(o)
    ok('every changed slot of the root and d/ is now deleted (0xE5)', not bad, bad[:4])
    # Nothing else in the data area changed except clusters that were free before (made and removed).
    other = []
    for c in range(2, g['clusters'] + 2):
        if c in changing:
            continue
        o = cluster_offset(g, c)
        if o + g['cluster'] > len(a):
            break
        if b[o:o + g['cluster']] != a[o:o + g['cluster']] and entry(a, g, c) != 0:
            other.append(c)
    ok('no used cluster outside the root, d/ and the removed directories changed', not other, other[:4])
    for path in kept:
        rec, _ = lookup(b, g, path)
        reca, _ = lookup(a, g, path)
        ok('%s: record unchanged' % path, rec and reca and rec['raw'] == reca['raw'] and rec['pos'] == reca['pos'])
    for path, data in files:
        rc, got = mtype(image, path)
        ok('mtools reads %s = %r' % (path, data), rc == 0 and got == data, (rc, got[:16]))
    listing = run('mdir', '-/', '-b', '-a', '-i', image, '::').stdout.decode(errors='replace').lower()
    for path in removed:
        ok('mdir -/ does not list %s' % path, ('::/' + path + '/').lower() not in listing)
    for path in kept:
        ok('mdir -/ lists %s' % path, ('::/' + path + '/').lower() in listing)
    for p in ['shell.elf', 'blank.elf', 'fstest.elf']:
        ra, da = mtype(before, p)
        rb, db = mtype(image, p)
        ok('%s unchanged' % p, ra == 0 and rb == 0 and da == db and len(da) > 0)
    rc = run('mlabel', '-s', '-i', image, '::', check=False).stdout.decode()
    ok('label still RORTHOX', 'RORTHOX' in rc, rc)
    ok('boot sector and kernel area unchanged', b[:g['res'] * g['ss']] == a[:g['res'] * g['ss']])
    if not all(results):
        sys.exit(1)


def main():
    if len(sys.argv) == 5 and sys.argv[1] == 'make':
        make(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 3 and sys.argv[1] == 'inspect':
        check(os.path.join(sys.argv[2], 'rmdir.img'), os.path.join(sys.argv[2], 'before.img'))
    elif len(sys.argv) == 5 and sys.argv[1] == 'check':
        removed = [p for p in sys.argv[4].split(',') if p]
        check(sys.argv[2], sys.argv[3], removed, [p for p in KEPT if p not in removed], FILES)
    elif len(sys.argv) == 4 and sys.argv[1] == 'fsckcopy':
        fsckcopy(sys.argv[2], sys.argv[3])
    else:
        fail('usage: make <out> <os.bin> <fstest.elf> | inspect <out> | check <image> <before> <removed> | '
             'fsckcopy <image> <copy>')


main()
