#!/usr/bin/env python3
"""Image and external checks for the rename/move backend proof (file_rename through the VFS).

  rename-image.py make <out dir> <os.bin>       -> <out>/before.img, counts.txt
  rename-image.py check <image> <before>        (the host check's final export; raw + mtools)

Fixture (root): label RORTHOX, KEEP.TXT, 'A file with a long name.txt', SHORT.TXT, RO.TXT (+r),
  d/ (NESTED.TXT, inner/ (deep/ (F.TXT))), 'A directory with a long name'/ (IN.TXT),
  full/ (62 empty files: its one cluster is full), rodir/ (+r, R.TXT), open/ (OPEN.TXT),
  every free cluster filled with 0xA5.
check knows the host check's successful moves (MOVES) and compares with raw reads and mtools only.
"""
import os
import shutil
import struct
import subprocess
import sys

# mtools dates every fixture file 2023-11-14 22:13:20 UTC, so the renames have a time to keep.
ENV = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C', TZ='UTC', SOURCE_DATE_EPOCH='1700000000')
LONG_FILE = 'A file with a long name.txt'
LONG_DIR = 'A directory with a long name'
FILES = [('KEEP.TXT', b'keep'), (LONG_FILE, b'long file\n'), ('SHORT.TXT', b'short\n'), ('RO.TXT', b'ro'),
         ('d/NESTED.TXT', b'nested\n'), ('d/inner/deep/F.TXT', b'deep\n'), (LONG_DIR + '/IN.TXT', b'in\n'),
         ('rodir/R.TXT', b'r'), ('open/OPEN.TXT', b'open')]
# (old path, new path, new parent path or '' for the root), in the order the host check makes them.
MOVES = [
    (LONG_FILE, 'SHORTER.TXT', ''),
    ('SHORT.TXT', 'd/A short file that got a long name.txt', 'd'),
    (LONG_DIR, 'd/inner/Moved dir', 'd/inner'),
    ('d/inner/deep', 'deep', ''),
    ('KEEP.TXT', 'full/Kept with a long name.txt', 'full'),
    ('open', 'd/moved', 'd'),
    ('d/inner', 'd/Inner renamed', 'd'),
]
# Content at the final paths (open/OPEN.TXT was appended to through a handle kept open over the move).
FINAL_FILES = [('SHORTER.TXT', b'long file\n'), ('d/A short file that got a long name.txt', b'short\n'),
               ('d/Inner renamed/Moved dir/IN.TXT', b'in\n'), ('deep/F.TXT', b'deep\n'),
               ('full/Kept with a long name.txt', b'keep'), ('d/moved/OPEN.TXT', b'open+more'),
               ('d/NESTED.TXT', b'nested\n'), ('RO.TXT', b'ro'), ('rodir/R.TXT', b'r')]


def fail(msg):
    print('rename-image: ' + msg, file=sys.stderr)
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
    """Live records (no label, no dot entries): short, name, pos, lfn positions, raw bytes."""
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
                if x[13] != lfn_checksum(r[:11]):
                    fail('bad long-name checksum at %d' % lo)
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
    """(record, parent cluster) by name (long or short, any case), from raw records; '' = root."""
    first = 0
    rec = None
    parent = 0
    if not path:
        return None, 0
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


def make(out, osbin):
    os.makedirs(out, exist_ok=True)
    image = os.path.join(out, 'before.img')
    tmp = os.path.join(out, 'payload.tmp')
    shutil.copyfile(osbin, image)
    run('mlabel', '-i', image, '::RORTHOX')
    for d in ('d', 'd/inner', 'd/inner/deep', LONG_DIR, 'full', 'rodir', 'open'):
        run('mmd', '-i', image, '::' + d)
    for path, data in FILES:
        mcopy_bytes(image, data, path, tmp)
    many = os.path.join(out, 'many')
    os.makedirs(many, exist_ok=True)
    names = []
    for i in range(62):
        p = os.path.join(many, 'F%02d.TXT' % i)
        open(p, 'wb').close()
        names.append(p)
    run('mcopy', '-i', image, *names, '::full/')
    shutil.rmtree(many)
    run('mattrib', '-i', image, '+r', '::RO.TXT')
    run('mattrib', '-i', image, '+r', '::rodir')
    os.remove(tmp)
    b = bytearray(open(image, 'rb').read())
    g = geometry(b)
    for c in range(2, g['clusters'] + 2):
        o = cluster_offset(g, c)
        if entry(b, g, c) == 0 and o + g['cluster'] <= len(b):
            b[o:o + g['cluster']] = b'\xa5' * g['cluster']
    open(image, 'wb').write(b)
    full, _ = lookup(b, g, 'full')
    if len(chain(b, g, first_cluster(full))) != 1 or len(records(b, g, first_cluster(full))) != 62 or \
            b[directory_slots(b, g, first_cluster(full))[-1]] == 0:
        fail('full/ is not exactly one full cluster')
    for alias, want in (('AFILEW~1.TXT', LONG_FILE), ('ADIREC~1', LONG_DIR)):
        rec, _ = lookup(b, g, alias)
        if not rec or rec['name'] != want or len(rec['lfn']) < 2:
            fail('alias %s is not %s' % (alias, want))
    with open(os.path.join(out, 'counts.txt'), 'w') as f:
        f.write('before.img %d\n' % g['clusters'])
    print('fixture: full/ cluster %d, d cluster %d' % (first_cluster(full), first_cluster(lookup(b, g, 'd')[0])))


results = []


def ok(what, cond, detail=''):
    results.append(bool(cond))
    print(('ok   ' if cond else 'FAIL ') + what + ('' if cond else (' (%s)' % (detail,) if detail != '' else '')))


def mtype(image, path):
    r = run('mtype', '-i', image, '::' + path, check=False)
    return r.returncode, r.stdout


def check(image, before):
    b = open(image, 'rb').read()
    a = open(before, 'rb').read()
    g = geometry(b)
    # The final path of every moved object (later moves of a parent carry earlier moves along).
    current = {}
    for old, new, _ in MOVES:
        for k, v in list(current.items()):
            if v.lower().startswith(old.lower() + '/'):
                current[k] = new + v[len(old):]
        current[old] = new
    changed_clusters = set()
    # Slots of the final moved records: a later move may reuse an earlier source's deleted slots.
    reused = set()
    for new in current.values():
        rec, _ = lookup(b, g, new)
        if rec:
            reused.update([rec['pos']] + rec['lfn'])
    for origin, new in current.items():
        rec_a, parent_a = lookup(a, g, origin)
        rec_b, parent_b = lookup(b, g, new)
        if not rec_a or not rec_b:
            ok('%s -> %s: found before and after' % (origin, new), False, (bool(rec_a), bool(rec_b)))
            continue
        is_dir = rec_a['raw'][11] & 0x10
        ok('%s -> %s: old name gone' % (origin, new), lookup(b, g, origin)[0] is None or origin.lower() == new.lower())
        ok('%s -> %s: new name %r' % (origin, new, rec_b['name']), rec_b['name'] == new.rsplit('/', 1)[-1] or
           (not rec_b['lfn'] and rec_b['short'].lower() == new.rsplit('/', 1)[-1].lower()), rec_b['name'])
        ra, rb = rec_a['raw'], rec_b['raw']
        # NTRes (byte 12) is 0 in every new record: mtools keeps lowercase 8.3 names in its case bits.
        same = [11, 13, 14, 15, 16, 17, 20, 21, 26, 27, 28, 29, 30, 31] if not is_dir else [11] + list(range(13, 32))
        ok('%s: record bytes kept (attr, stamps, cluster%s)' % (new, '' if is_dir else ', size'),
           all(ra[k] == rb[k] or (k == 11 and rb[k] == ra[k] | 0x20) for k in same),
           [k for k in same if ra[k] != rb[k]])
        ok('%s: NTRes 0' % new, rb[12] == 0)
        if not is_dir:
            # A rename keeps every time field: mtools dated the fixtures (not 1980, so a reset shows).
            ok('%s: archive bit set, time fields unchanged' % new, rb[11] & 0x20 and ra[13:20] == rb[13:20] and
               ra[22:26] == rb[22:26] and ra[24:26] != b'\x21\x00', (ra[13:26].hex(), rb[13:26].hex()))
        ch_a = chain(a, g, first_cluster(rec_a))
        ok('%s: same chain %s in FAT 1 and FAT 2' % (new, ch_a if len(ch_a) < 6 else len(ch_a)),
           ch_a == chain(b, g, first_cluster(rec_b)) == chain(b, g, first_cluster(rec_b), 1))
        slots = [rec_a['pos']] + rec_a['lfn']
        ok('%s: old short record and %d long-name records are 0xE5, other bytes kept (or reused by a later move)' %
           (origin, len(rec_a['lfn'])),
           all((b[o] == 0xE5 and b[o + 1:o + 32] == a[o + 1:o + 32]) or o in reused for o in slots),
           [hex(b[o]) for o in slots])
        if is_dir:
            c = first_cluster(rec_b)
            o = cluster_offset(g, c)
            _, want_parent = lookup(b, g, new)
            ok('%s: `.` kept, `..` -> %d' % (new, want_parent), b[o:o + 32] == a[o:o + 32] and
               b[o + 32:o + 58] == a[o + 32:o + 58] and struct.unpack_from('<H', b, o + 58)[0] == want_parent and
               b[o + 60:o + 64] == a[o + 60:o + 64], struct.unpack_from('<H', b, o + 58)[0])
            # Its other slots: d/moved's OPEN.TXT grew, d/Inner renamed lost deep and got Moved dir.
            if new not in ('d/moved', 'd/Inner renamed'):
                ok('%s: rest of its first cluster unchanged' % new, b[o + 64:o + g['cluster']] == a[o + 64:o + g['cluster']])
            changed_clusters.add(c)
    # FAT: the only change is full/ growing by one cluster.
    full_a, _ = lookup(a, g, 'full')
    ch_full = chain(b, g, first_cluster(full_a))
    ok('full/ grew to 2 clusters in both FATs', len(ch_full) == 2 and ch_full == chain(b, g, first_cluster(full_a), 1),
       ch_full)
    want = bytearray(fat(a, g, 0))
    if len(ch_full) == 2:
        struct.pack_into('<H', want, ch_full[0] * 2, ch_full[1])
        struct.pack_into('<H', want, ch_full[1] * 2, 0xFFFF)
        o = cluster_offset(g, ch_full[1])
        recs = records(b, g, first_cluster(full_a))
        ok('full/ new cluster: one long-named record, then zeroes', len(recs) == 63 and
           all(x == 0 for x in b[o + 32 * 3:o + g['cluster']]), len(recs))
    ok('FAT 1 = before plus the growth link and EOC only', fat(b, g, 0) == bytes(want))
    ok('FAT 2 = FAT 1', fat(b, g, 1) == fat(b, g, 0))
    # Data clusters: only directory clusters of the parents involved, moved dirs' `..`, the growth
    # cluster and OPEN.TXT's data may change; every other used cluster is byte-identical.
    allowed = set(changed_clusters) | set(ch_full)
    for p in ('d', 'd/inner'):
        rec, _ = lookup(a, g, p)
        allowed.update(chain(a, g, first_cluster(rec)))
    rec, _ = lookup(a, g, 'open/OPEN.TXT')
    allowed.update(chain(a, g, first_cluster(rec)))
    other = []
    for c in range(2, g['clusters'] + 2):
        o = cluster_offset(g, c)
        if c in allowed or o + g['cluster'] > len(a):
            continue
        if b[o:o + g['cluster']] != a[o:o + g['cluster']]:
            other.append(c)
    ok('no other cluster changed (free ones still 0xA5)', not other, other[:4])
    for path, data in FINAL_FILES:
        rc, got = mtype(image, path)
        ok('mtools reads %s = %r' % (path, data), rc == 0 and got == data, (rc, got[:16]))
    listing = run('mdir', '-/', '-b', '-a', '-i', image, '::').stdout.decode(errors='replace')
    for origin, new in current.items():
        ok('mdir -/ lists %s, not %s' % (new, origin), ('::/' + new).lower() in listing.lower() and
           ('::/' + origin).lower() + '\n' not in listing.lower() and ('::/' + origin + '/').lower() not in listing.lower())
    for p in ['shell.elf', 'blank.elf']:
        ra, da = mtype(before, p)
        rb, db = mtype(image, p)
        ok('%s unchanged' % p, ra == 0 and rb == 0 and da == db and len(da) > 0)
    rc = run('mlabel', '-s', '-i', image, '::', check=False).stdout.decode()
    ok('label still RORTHOX', 'RORTHOX' in rc, rc)
    ok('boot sector and kernel area unchanged', b[:g['res'] * g['ss']] == a[:g['res'] * g['ss']])
    print('inspection: %d ok, %d FAIL' % (results.count(True), results.count(False)))
    if not all(results):
        sys.exit(1)


def main():
    if len(sys.argv) == 4 and sys.argv[1] == 'make':
        make(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 4 and sys.argv[1] == 'check':
        check(sys.argv[2], sys.argv[3])
    else:
        fail('usage: make <out> <os.bin> | check <image> <before>')


main()
