#!/usr/bin/env python3
"""Disk image and external checks for file-open-long.sh (syscall 25, the extended open).

  open-long-image.py make <out dir> <os.bin> <fstest.elf>
  open-long-image.py inspect <out dir>                (after the guest ran 'fstest.elf open-long')

make     writes <out>/open-long.img, a copy of os.bin made with mtools (and a few raw records)
         that holds: fstest.elf; the directories full and d; RO.TXT ("read only\\n", read-only);
         the volume label RORTHOX in the root (mlabel); and in full every free slot of its one
         cluster used by an empty 8.3 file F0000002..., so the next name must grow the directory.
         It also writes before.img (the same image, for the host check and for comparisons) and
         counts.txt ("open-long.img <clusters>") for the fsck.fat check.
inspect  reads <out>/open-long.img with mtools and raw reads only, never with the kernel's
         ideas: what the guest must have created is there with the right bytes (Mixed.txt,
         'Long created name.txt', full/'Grown mixed.txt', a 259-character path in d), what it
         must have refused is not there (Should not exist.txt, full/NEW.TXT, a file called like
         the volume label), the read-only file and every other file are unchanged, the label is
         still the only record that has its name, the full directory went from one cluster to two
         with every old record byte for byte as before, and both FAT copies are equal.
Prints one "ok <what>" or "FAIL <what>" line per check.
"""
import os
import shutil
import struct
import subprocess
import sys

ENV = dict(os.environ, MTOOLS_SKIP_CHECK='1', LC_ALL='C')
LONG259 = 'd/' + 'a' * 250 + '.txt'      # "0:/" + this = 3 + 256 = 259 characters


def fail(msg):
    print('open-long-image: ' + msg, file=sys.stderr)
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


def root_records(b, g):
    return [(g['root'] + i, b[g['root'] + i:g['root'] + i + 32]) for i in range(0, g['roots'] * 32, 32)]


def chain(b, g, first):
    out = []
    c = first
    while c < 0xFFF8:
        if c < 2 or c in out:
            fail('broken chain at %d' % c)
        out.append(c)
        c = struct.unpack_from('<H', b, g['res'] * g['ss'] + c * 2)[0]
    return out


def full_directory(b, g):
    for _, r in root_records(b, g):
        if r[:11] == b'FULL       ' and r[11] & 0x10:
            first = struct.unpack_from('<H', r, 26)[0]
            cl = chain(b, g, first)
            return cl, [b[g['data'] + (c - 2) * g['cluster']:g['data'] + (c - 1) * g['cluster']] for c in cl]
    fail('no directory FULL')


def make(out, osbin, fstest):
    os.makedirs(out, exist_ok=True)
    image = os.path.join(out, 'open-long.img')
    shutil.copyfile(osbin, image)
    run('mcopy', '-i', image, fstest, '::fstest.elf')
    run('mmd', '-i', image, '::full')
    run('mmd', '-i', image, '::d')
    ro = os.path.join(out, 'readonly.txt')
    with open(ro, 'wb') as f:
        f.write(b'read only\n')
    run('mcopy', '-i', image, ro, '::RO.TXT')
    run('mattrib', '-i', image, '+r', '::RO.TXT')
    run('mlabel', '-i', image, '::RORTHOX')
    b = bytearray(open(image, 'rb').read())
    g = geometry(b)
    cl, _ = full_directory(b, g)
    if len(cl) != 1:
        fail('full is not one cluster')
    start = g['data'] + (cl[0] - 2) * g['cluster']
    if b[start + 64:start + 96] != bytes(32):
        fail('full has more than . and ..')
    for i in range(2, g['cluster'] // 32):
        rec = bytearray(32)
        rec[:11] = ('F%07d' % i).encode() + b'   '
        rec[11] = 0x20
        b[start + i * 32:start + (i + 1) * 32] = rec
    with open(image, 'wb') as f:
        f.write(b)
    shutil.copyfile(image, os.path.join(out, 'before.img'))
    with open(os.path.join(out, 'counts.txt'), 'w') as f:
        f.write('open-long.img %d\n' % g['clusters'])
    print('full directory: cluster %d, %d slots of %d bytes used' % (cl[0], g['cluster'] // 32, 32))


results = []


def ok(what, cond, detail=''):
    results.append(bool(cond))
    print(('ok   ' if cond else 'FAIL ') + what + ('' if cond else (' (%s)' % detail if detail else '')))


def mtype(image, path):
    r = run('mtype', '-i', image, '::' + path, check=False)
    return r.returncode, r.stdout, r.stderr


def inspect(out):
    image = os.path.join(out, 'open-long.img')
    before = os.path.join(out, 'before.img')
    b = open(image, 'rb').read()
    a = open(before, 'rb').read()
    g = geometry(b)
    listing = run('mdir', '-b', '-a', '-s', '-i', image, '::').stdout.decode(errors='replace')
    names = set(x.strip().lstrip(':/').lower() for x in listing.splitlines())
    for path, want in [('Mixed.txt', b'mixed'), ('Long created name.txt', b'final'),
                       ('full/Grown mixed.txt', b'grown'), (LONG259, b'edge')]:
        rc, data, err = mtype(image, path)
        ok('mtools reads %s = %r' % (path if len(path) < 40 else path[:12] + '...' + path[-8:], want),
           rc == 0 and data == want, (rc, data[:20], err[:60]))
    ok('Mixed.txt is in the listing', 'mixed.txt' in names)
    rc, data, _ = mtype(image, 'RO.TXT')
    ok('the read-only file is unchanged', rc == 0 and data == b'read only\n')
    attr = run('mattrib', '-i', image, '::RO.TXT').stdout.decode()
    ok('the read-only file is still read-only', attr.strip().startswith('R') or ' R ' in attr, attr)
    for path in ['Should not exist.txt', 'full/NEW.TXT', 'RORTHOX', 'RORTHOX.TXT', 'd/RORTHOX']:
        rc, data, _ = mtype(image, path)
        ok('refused name is absent: ' + path, rc != 0 and not data)
    for p in ['shell.elf', 'blank.elf', 'fstest.elf']:
        ra, da, _ = mtype(before, p)
        rb, db, _ = mtype(image, p)
        ok('%s unchanged' % p, ra == 0 and rb == 0 and da == db and len(da) > 0)
    # The volume label: still the only root record with that name, and its bytes are as they were.
    labels = [(o, r) for o, r in root_records(b, g) if r[:11] == b'RORTHOX    ' and r[0] != 0xE5]
    old_labels = [(o, r) for o, r in root_records(a, g) if r[:11] == b'RORTHOX    ' and r[0] != 0xE5]
    ok('the root has one record named RORTHOX: the volume label (attribute 0x08)',
       len(labels) == 1 and labels[0][1][11] == 0x08 and labels[0][1] == old_labels[0][1], labels)
    # The full directory: one cluster before, two after, the old records as they were.
    cb, db_ = full_directory(a, g)
    ca, da_ = full_directory(b, g)
    ok('full: one cluster before, two after', len(cb) == 1 and len(ca) == 2, (cb, ca))
    ok('full: every old record is unchanged', da_[0] == db_[0])
    ok("full: the new cluster holds 'Grown mixed.txt' (two long-name records and the short entry), nothing else live",
       sum(1 for i in range(0, g['cluster'], 32) if da_[1][i] not in (0x00, 0xE5)) == 3,
       [da_[1][i:i + 1] for i in range(0, g['cluster'], 32)][:4])
    f1 = b[g['res'] * g['ss']:(g['res'] + g['spf']) * g['ss']]
    f2 = b[(g['res'] + g['spf']) * g['ss']:(g['res'] + 2 * g['spf']) * g['ss']]
    ok('both FAT copies are equal', f1 == f2)
    # The boot sector, reserved area and the other FAT-independent bytes outside the data area are untouched.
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
