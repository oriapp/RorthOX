#!/usr/bin/env python3
"""The legacy RorthOX disk layout, made explicitly, for the tests that depend on it.

The FAT tests were written for the layout bin/os.bin had up to now: 512-byte sectors, 64 KiB
clusters (128 sectors), 200 reserved sectors (boot sector + kernel), 2 FATs of 256 sectors, a
root directory of 64 entries and a BPB of 7,812,500 sectors (61,029 clusters, FAT16), while the
file is only the boot sector, the kernel and 16 MiB. The image is built here from that recipe
(the same steps the Makefile used), whatever layout bin/os.bin has, so those tests keep checking
the same cases.

  legacy-fat-image.py history <out>     the image the old Makefile recipe gives: bin/boot.bin with
                                        the legacy BPB, the kernel area, 16 MiB of zeroes, FAT
                                        entries 0 and 1 set, shell.elf and blank.elf copied in by
                                        mtools and made read-only. The BPB has the label RORTHOX
                                        but the root has no label entry (fsck.fat reports that).
  legacy-fat-image.py labelled <out>    the same, plus the root label entry RORTHOX (mlabel), so
                                        fsck.fat finds nothing on the unchanged image: for tests
                                        that write and then expect a clean volume.
  legacy-fat-image.py check <image>     exit 1 unless the image has the legacy BPB and length.
  legacy-fat-image.py batch7 <out>      the layout bin/os.bin had before the boot area grew (batch 7):
                                        256 reserved sectors, 4-sector clusters, 512 root entries,
                                        32-sector FATs, 32,968 sectors (8,154 clusters), the root
                                        label entry, shipped programs read-only. fsck.fat finds
                                        nothing on it. Prints the geometry as key=value lines.

Run from the repository root after 'make all'. Prints the geometry as key=value lines. The kernel
area (sectors 1-199) is bin/kernel.bin when it fits there and 199 sectors of zeroes otherwise;
the image is the boot sector, the kernel area and 16 MiB long.

These images are disks, not boot media. The boot code comes from this build and loads this
build's KERNEL_SECTORS from sector 1 on, not the 199 the legacy BPB leaves for a kernel: it reads
the start of the legacy FAT 1 along with the kernel area, and with a kernel area of zeroes it
jumps into zeroes. Tests start bin/kernel.bin through QEMU's Multiboot loader (qemu-lib.sh
Q_KERNEL) with the image as drive 0.
"""
import os
import struct
import subprocess
import sys

SECTOR = 512
RESERVED = 200
SECTORS_PER_FAT = 256
TOTAL_SECTORS = 7812500
CLUSTERS = 61029
DATA_BYTES = 16 * 1024 * 1024
LABEL = b'RORTHOX    '
SHIPPED = ('programs/shell/build/shell.elf', 'programs/blank/build/blank.elf')

# The legacy BPB and extended BPB, bytes 3-61 of the boot sector.
BPB = (b'RORTHOX ' + struct.pack('<HBHBHHBHHHII', SECTOR, 0x80, RESERVED, 2, 64, 0, 0xF8,
                                 SECTORS_PER_FAT, 0x20, 0x40, 0, TOTAL_SECTORS)
       + struct.pack('<BBBI', 0x80, 0, 0x29, 0xD105) + LABEL + b'FAT16   ')


# The layout of bin/os.bin up to batch 9: the Makefile's recipe with these numbers (see 'batch7').
B7_RESERVED = 256
B7_SECTORS_PER_FAT = 32
B7_SECTORS_PER_CLUSTER = 4
B7_ROOT_ENTRIES = 512
B7_TOTAL_SECTORS = 32968
B7_CLUSTERS = (B7_TOTAL_SECTORS - B7_RESERVED - 2 * B7_SECTORS_PER_FAT - B7_ROOT_ENTRIES * 32 // SECTOR) // B7_SECTORS_PER_CLUSTER
B7_BPB = (b'RORTHOX ' + struct.pack('<HBHBHHBHHHII', SECTOR, B7_SECTORS_PER_CLUSTER, B7_RESERVED, 2, B7_ROOT_ENTRIES,
                                    B7_TOTAL_SECTORS, 0xF8, B7_SECTORS_PER_FAT, 0x20, 0x40, 0, 0)
          + struct.pack('<BBBI', 0x80, 0, 0x29, 0xD105) + LABEL + b'FAT16   ')


def fail(msg):
    print('legacy-fat-image: ' + msg, file=sys.stderr)
    sys.exit(1)


def read(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError as e:
        fail('%s (run make all first)' % e)


def run(*cmd):
    if subprocess.run(cmd).returncode != 0:
        fail('%s failed' % ' '.join(cmd))


def kernel_area(kernel):
    """bin/kernel.bin if it fits in the legacy kernel area, else that area as zeroes."""
    if len(kernel) <= (RESERVED - 1) * SECTOR:
        return kernel
    return bytes((RESERVED - 1) * SECTOR)


def check(path):
    data = read(path)
    area = len(kernel_area(read('bin/kernel.bin')))
    if len(data) < 512 or data[3:62] != BPB or data[510:512] != b'\x55\xaa':
        fail('%s: not the legacy BPB' % path)
    if len(data) != SECTOR + area + DATA_BYTES:
        fail('%s: %d bytes, the legacy recipe gives %d' % (path, len(data), SECTOR + area + DATA_BYTES))
    fat1 = data[RESERVED * SECTOR:(RESERVED + SECTORS_PER_FAT) * SECTOR]
    fat2 = data[(RESERVED + SECTORS_PER_FAT) * SECTOR:(RESERVED + 2 * SECTORS_PER_FAT) * SECTOR]
    if fat1 != fat2 or fat1[:4] != b'\xf8\xff\xff\xff':
        fail('%s: FAT copies differ or entries 0 and 1 are wrong' % path)
    print('clusters=%d' % CLUSTERS)
    print('total_bytes=%d' % (TOTAL_SECTORS * SECTOR))
    print('image_bytes=%d' % len(data))


def build(variant, out):
    boot, kernel = read('bin/boot.bin'), read('bin/kernel.bin')
    if len(boot) != SECTOR or boot[510:512] != b'\x55\xaa':
        fail('bin/boot.bin is not a boot sector')
    image = bytearray(boot[:3] + BPB + boot[62:] + kernel_area(kernel) + bytes(DATA_BYTES))
    for fat in (RESERVED, RESERVED + SECTORS_PER_FAT):
        image[fat * SECTOR:fat * SECTOR + 4] = b'\xf8\xff\xff\xff'
    tmp = out + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(image)
    os.replace(tmp, out)
    run('mcopy', '-i', out, *SHIPPED, '::')
    run('mattrib', '-i', out, '+r', *('::' + os.path.basename(p) for p in SHIPPED))
    if variant == 'labelled':
        run('mlabel', '-i', out, '::' + LABEL.decode().strip())
    check(out)


def build_batch7(out):
    boot, kernel = read('bin/boot.bin'), read('bin/kernel.bin')
    if len(boot) != SECTOR or boot[510:512] != b'\x55\xaa':
        fail('bin/boot.bin is not a boot sector')
    area = (B7_RESERVED - 1) * SECTOR
    kernel = kernel if len(kernel) <= area else bytes(area)
    image = bytearray(boot[:3] + B7_BPB + boot[62:] + kernel + bytes(B7_TOTAL_SECTORS * SECTOR - SECTOR - len(kernel)))
    for fat in (B7_RESERVED, B7_RESERVED + B7_SECTORS_PER_FAT):
        image[fat * SECTOR:fat * SECTOR + 4] = b'\xf8\xff\xff\xff'
    root = (B7_RESERVED + 2 * B7_SECTORS_PER_FAT) * SECTOR
    image[root:root + 12] = LABEL + b'\x08'
    tmp = out + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(image)
    os.replace(tmp, out)
    run('mcopy', '-i', out, *SHIPPED, '::')
    run('mattrib', '-i', out, '+r', *('::' + os.path.basename(p) for p in SHIPPED))
    data = read(out)
    if len(data) != B7_TOTAL_SECTORS * SECTOR or data[3:62] != B7_BPB:
        fail('%s: not the batch 7 layout' % out)
    print('clusters=%d' % B7_CLUSTERS)
    print('total_bytes=%d' % len(data))


def main(argv):
    if len(argv) == 2 and argv[0] in ('history', 'labelled'):
        build(argv[0], argv[1])
    elif len(argv) == 2 and argv[0] == 'batch7':
        build_batch7(argv[1])
    elif len(argv) == 2 and argv[0] == 'check':
        check(argv[1])
    else:
        fail('usage: see the top of this file')


if __name__ == '__main__':
    main(sys.argv[1:])
