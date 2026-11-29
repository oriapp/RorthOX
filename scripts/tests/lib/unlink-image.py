#!/usr/bin/env python3
"""Image and external checks for the unlink (syscall 20) proof.

  unlink-image.py make <out dir> <os.bin> <fstest.elf>
  unlink-image.py inspect <out dir>        (after the guest ran 'fstest.elf unlink')

make writes <out>/unlink.img and before.img (same bytes) and counts.txt. Root: fstest.elf,
ROOT.TXT, EMPTY.TXT (0 bytes), 'A long file name for unlink test.txt' (5000 bytes, 3 clusters,
its 3 long-name slots + short slot cross a root sector: slots 14,15 | 16,17 of a sector),
'Second long name.txt', BUSY.TXT, 'Busy long name.txt', RO.TXT (read-only), KEEP.TXT,
d/ (NESTED.TXT, 'Nested long name in d.txt' 3000 bytes, its set crossing d's first sector
boundary), rodir/ (read-only directory) with IN.TXT, and the label RORTHOX.
inspect checks with mtools and raw reads only.
"""
import os
import shutil
import struct
import subprocess
import sys

ENV = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C')
LONG = 'A long file name for unlink test.txt'
SECOND = 'Second long name.txt'
BUSYLONG = 'Busy long name.txt'
NESTLONG = 'Nested long name in d.txt'
REMOVED = ['ROOT.TXT', 'EMPTY.TXT', LONG, SECOND, 'BUSY.TXT', 'd/NESTED.TXT', 'd/' + NESTLONG]
ALIASES = {LONG: 'ALONGF~1.TXT', SECOND: 'SECOND~1.TXT', BUSYLONG: 'BUSYLO~1.TXT', 'd/' + NESTLONG: 'NESTED~1.TXT'}


def fail(msg):
    print('unlink-image: ' + msg, file=sys.stderr)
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


def chain(b, g, first):
    out = []
    c = first
    while 2 <= c < 0xFFF8:
        if c in out:
            fail('loop at %d' % c)
        out.append(c)
        c = entry(b, g, c)
    return out


def cluster_offset(g, c):
    return g['data'] + (c - 2) * g['cluster']


def directory_slots(b, g, first):
    """Absolute offsets of every slot of a directory (root when first == 0)."""
    if not first:
        return [g['root'] + i * 32 for i in range(g['roots'])]
    return [cluster_offset(g, c) + i for c in chain(b, g, first) for i in range(0, g['cluster'], 32)]


def lfn_checksum(alias):
    s = 0
    for x in alias:
        s = (((s & 1) << 7) + (s >> 1) + x) & 0xFF
    return s


def records(b, g, first):
    """Live short records: (short name bytes, offset, [lfn offsets], record bytes)."""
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
        if r[11] & 0x08:
            run_ = []
            continue
        out.append((bytes(r[:11]), o, list(run_), bytes(r)))
        run_ = []
    return out


def find(b, g, path):
    """Locate a file by mtools' alias (via mdir) to avoid our own long-name decoding."""
    parts = path.split('/')
    first = 0
    rec = None
    for i, p in enumerate(parts):
        alias = short_of(b, g, first, p)
        rec = [x for x in records(b, g, first) if x[0] == alias]
        if len(rec) != 1:
            return None
        rec = rec[0]
        if i + 1 < len(parts):
            first = struct.unpack_from('<H', rec[3], 26)[0]
    return rec, first


SHORTS = {}


def short_of(b, g, first, name):
    if (first, name) in SHORTS:
        return SHORTS[(first, name)]
    full = ALIASES.get(name) or ALIASES.get('d/' + name) or name.upper()
    base, _, ext = full.partition('.')
    return (base.ljust(8) + ext.ljust(3)).encode()


def mcopy_bytes(image, data, dest, tmp):
    with open(tmp, 'wb') as f:
        f.write(data)
    run('mcopy', '-i', image, tmp, '::' + dest)


def root_free_slot(image):
    b = open(image, 'rb').read()
    g = geometry(b)
    for i in range(g['roots']):
        if b[g['root'] + i * 32] == 0:
            return i
    fail('root full')


def dir_free_slot(image, name):
    b = open(image, 'rb').read()
    g = geometry(b)
    d = [x for x in records(b, g, 0) if x[0] == name.ljust(11).encode()][0]
    slots = directory_slots(b, g, struct.unpack_from('<H', d[3], 26)[0])
    for i, o in enumerate(slots):
        if b[o] == 0:
            return i
    fail('dir full')


def make(out, osbin, fstest):
    os.makedirs(out, exist_ok=True)
    image = os.path.join(out, 'unlink.img')
    tmp = os.path.join(out, 'payload.tmp')
    shutil.copyfile(osbin, image)
    run('mcopy', '-i', image, fstest, '::fstest.elf')
    mcopy_bytes(image, b'root\n', 'ROOT.TXT', tmp)
    mcopy_bytes(image, b'', 'EMPTY.TXT', tmp)
    n = 0
    while root_free_slot(image) % 16 != 14:
        n += 1
        mcopy_bytes(image, b'', 'FILL%04d.TXT' % n, tmp)
    mcopy_bytes(image, bytes((i * 7) & 0xFF for i in range(5000)), LONG, tmp)
    mcopy_bytes(image, b'second\n', SECOND, tmp)
    mcopy_bytes(image, b'busy\n', 'BUSY.TXT', tmp)
    mcopy_bytes(image, b'busy long\n', BUSYLONG, tmp)
    mcopy_bytes(image, b'read only\n', 'RO.TXT', tmp)
    run('mattrib', '-i', image, '+r', '::RO.TXT')
    mcopy_bytes(image, b'keep', 'KEEP.TXT', tmp)
    run('mmd', '-i', image, '::d')
    mcopy_bytes(image, b'nested\n', 'd/NESTED.TXT', tmp)
    m = 0
    while dir_free_slot(image, 'D') % 16 != 15:
        m += 1
        mcopy_bytes(image, b'', 'd/FILL%04d.TXT' % m, tmp)
    mcopy_bytes(image, bytes((i * 13) & 0xFF for i in range(3000)), 'd/' + NESTLONG, tmp)
    run('mmd', '-i', image, '::rodir')
    mcopy_bytes(image, b'in\n', 'rodir/IN.TXT', tmp)
    run('mattrib', '-i', image, '+r', '::rodir')
    run('mlabel', '-i', image, '::RORTHOX')
    os.remove(tmp)
    b = open(image, 'rb').read()
    g = geometry(b)
    # mtools' aliases are what fstest uses for the alias cases: check them here.
    for path, alias in ALIASES.items():
        rc = run('mtype', '-i', image, '::' + path.rsplit('/', 1)[0] + '/' + alias if '/' in path else '::' + alias,
                 check=False).returncode
        if rc != 0:
            fail('alias %s of %s not made by mtools' % (alias, path))
    for path in REMOVED + [BUSYLONG]:
        f = find(b, g, path)
        if not f:
            fail('no record for ' + path)
    rec, _ = find(b, g, LONG)
    if len(rec[2]) != 3 or (rec[2][0] - g['root']) // 32 % 16 != 14:
        fail('long set not crossing a root sector: %s' % rec[2])
    rec, _ = find(b, g, 'd/' + NESTLONG)
    if len(rec[2]) != 2:
        fail('nested set: %s' % rec[2])
    shutil.copyfile(image, os.path.join(out, 'before.img'))
    with open(os.path.join(out, 'counts.txt'), 'w') as f:
        f.write('unlink.img %d\n' % g['clusters'])
    print('fixture: %d root fillers, %d fillers in d' % (n, m))


results = []


def ok(what, cond, detail=''):
    results.append(bool(cond))
    print(('ok   ' if cond else 'FAIL ') + what + ('' if cond else (' (%s)' % (detail,) if detail != '' else '')))


def mtype(image, path):
    r = run('mtype', '-i', image, '::' + path, check=False)
    return r.returncode, r.stdout


def inspect(out):
    image = os.path.join(out, 'unlink.img')
    before = os.path.join(out, 'before.img')
    b = open(image, 'rb').read()
    a = open(before, 'rb').read()
    g = geometry(b)
    for path in [p for p in REMOVED if p != LONG] + [ALIASES[SECOND], 'd/' + ALIASES['d/' + NESTLONG]]:
        rc, data = mtype(image, path)
        ok('mtools: %s is gone' % path, rc != 0 and not data)
    listing = run('mdir', '-b', '-a', '-s', '-i', image, '::').stdout.decode(errors='replace').lower()
    for path in REMOVED:
        if path != LONG:
            ok('mdir -s: no %s' % path, ('/' + path.lower()) not in listing)
    for path, want in [(LONG, b'again'), ('RO.TXT', b'read only\n'), ('KEEP.TXT', b'keep'),
                       (BUSYLONG, b'busy long\n'), ('rodir/IN.TXT', b'in\n')]:
        rc, data = mtype(image, path)
        ok('mtools reads %s = %r' % (path, want), rc == 0 and data == want, (rc, data[:16]))
    for p in ['shell.elf', 'blank.elf', 'fstest.elf']:
        ra, da = mtype(before, p)
        rb, db = mtype(image, p)
        ok('%s unchanged' % p, ra == 0 and rb == 0 and da == db and len(da) > 0)
    attr = run('mattrib', '-i', image, '::RO.TXT').stdout.decode()
    ok('RO.TXT and rodir still read-only (mattrib, raw attribute)', ' R ' in ' ' + attr[:8] + ' ' and
       find(b, g, 'RO.TXT')[0][3][11] & 1 and find(b, g, 'RODIR')[0][3][11] & 1, attr)
    # The reused long name's live records (its new set may sit in freed slots).
    new, _ = find(b, g, LONG)
    reused = set([new[1]] + new[2])
    ok('reused name: short record + 3 long-name records', len(new[2]) == 3, new[2])
    ok('reused name: its long-name records carry its checksum',
       all(b[o + 13] == lfn_checksum(new[0]) for o in new[2]))
    freed = set()
    for path in REMOVED:
        (rec, first) = find(a, g, path)
        slots = [rec[1]] + rec[2]
        pure = [o for o in slots if o not in reused]
        ok('%s: every slot (%d, %d long-name) tombstoned: 0xE5 first, other 31 bytes as before' % (path, len(slots), len(rec[2])),
           all(b[o] == 0xE5 and b[o + 1:o + 32] == a[o + 1:o + 32] for o in pure),
           [(o, b[o]) for o in pure if b[o] != 0xE5])
        if path != LONG:
            ok('%s: no slot reused' % path, len(pure) == len(slots))
        c = struct.unpack_from('<H', rec[3], 26)[0]
        freed |= set(chain(a, g, c)) if c else set()
    ok('the removed files had 3 + 2 + 4 clusters (5000 bytes, 3000 bytes, four small)', len(freed) == 9, len(freed))
    new_chain = set(chain(b, g, struct.unpack_from('<H', new[3], 26)[0]))
    for copy in (0, 1):
        ok('FAT%d: every freed cluster is free (or now the reused file\'s)' % (copy + 1),
           all(entry(b, g, c, copy) == 0 for c in freed - new_chain),
           [(c, entry(b, g, c, copy)) for c in freed - new_chain if entry(b, g, c, copy)])
    free_a = sum(1 for c in range(2, g['clusters'] + 2) if entry(a, g, c) == 0)
    free_b = sum(1 for c in range(2, g['clusters'] + 2) if entry(b, g, c) == 0)
    ok('free clusters: before + freed - reused file', free_b == free_a + len(freed) - len(new_chain),
       (free_a, free_b, len(freed), len(new_chain)))
    ok('both FAT copies are equal', fat(b, g, 0) == fat(b, g, 1))
    ok('no 0x00 written into a directory slot that was in use before',
       all(b[o] != 0 for path in REMOVED for o in [find(a, g, path)[0][1]] + find(a, g, path)[0][2]))
    ok('boot sector and kernel area unchanged', b[:g['res'] * g['ss']] == a[:g['res'] * g['ss']])
    if not all(results):
        sys.exit(1)


def main():
    if len(sys.argv) == 5 and sys.argv[1] == 'make':
        make(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 3 and sys.argv[1] == 'inspect':
        inspect(sys.argv[2])
    else:
        fail('usage: make <out> <os.bin> <fstest.elf> | inspect <out>')


main()
