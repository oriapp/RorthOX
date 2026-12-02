#!/usr/bin/env bash
#
# bin/os.bin has exactly the FAT16 layout of config.mk (read from build/config/rorthox-config.inc, which the
# build writes from it), fully backed, and fsck.fat finds nothing on it:
#   sector 0     boot sector: BPB with SECTOR_SIZE bytes/sector, SECTORS_PER_CLUSTER, RESERVED_SECTORS, 2 FATs,
#                ROOT_DIR_ENTRIES root entries, TOTAL_SECTORS as TotSec16 (or TotSec32 when it doesn't fit),
#                SECTORS_PER_FAT; signature 55 AA
#   sector 1 up  kernel.bin, then zeroes up to sector RESERVED_SECTORS
#   next         FAT 1, FAT 2: equal, one entry for every cluster, nothing past the last cluster
#   next         root directory: the label entry RORTHOX (attribute 0x08, no cluster, size 0) in slot 0
#   next         data: whole clusters (FAT16), up to the end of the file, which is TOTAL_SECTORS long
# The geometry must match an image that mkfs.fat formats with the same values and no alignment: every BPB
# field from byte 11 on (media, drive, signature, label, type, hidden sectors) but the CHS heads and the
# volume ID, which the build sets itself. On copies: a one-byte file takes one cluster; ROOT_DIR_ENTRIES - 1
# files fit in the root next to the label and the next one doesn't, through mtools and through the kernel
# (filetest.elf fullroot creates the last file and gets -ENOSPC for the next one, reported on the debug log),
# and fsck.fat still finds nothing afterwards. bin/os.bin must not change.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat   MKFS_FAT=mkfs.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/filetest/build/filetest.elf
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin image-layout "$PROGRAM" bin/boot.bin bin/kernel.bin build/config/rorthox-config.inc
rm -rf "$OUT"/*

# The layout, from the values the build was made with.
cfg() { echo $(($(sed -n "s/^%define $1 \(0x[0-9A-Fa-f]*\|[0-9]*\)\$/\1/p" build/config/rorthox-config.inc))); }
SECTOR=$(cfg SECTOR_SIZE) RES=$(cfg RESERVED_SECTORS) SPF=$(cfg SECTORS_PER_FAT) SPC=$(cfg SECTORS_PER_CLUSTER)
ROOT=$(cfg ROOT_DIR_ENTRIES) TOTAL=$(cfg TOTAL_SECTORS)
ROOT_SECTOR=$((RES + 2 * SPF))
DATA_SECTOR=$((ROOT_SECTOR + (ROOT * 32 + SECTOR - 1) / SECTOR))
CLUSTERS=$(((TOTAL - DATA_SECTOR) / SPC))
IMAGE_BYTES=$((TOTAL * SECTOR))
CLUSTER_BYTES=$((SPC * SECTOR))
FILES=$((ROOT - 1))   # a full root: every slot but the label's

echo "image-layout: bin/os.bin"
python3 - bin/os.bin bin/boot.bin bin/kernel.bin > "$OUT/layout.txt" 2>&1 << 'EOF' || true
import struct, sys
image, boot, kernel = (open(p, 'rb').read() for p in sys.argv[1:4])
(oem, bps, spc, rsvd, fats, roots, tot16, media, spf, spt, heads, hidden, tot32, drive, res, sig, volid,
 label, fstype) = struct.unpack_from('<8sHBHBHHBHHHIIBBBI11s8s', image, 3)
total = tot16 or tot32
print('bytes_per_sector=%d sectors_per_cluster=%d reserved=%d fats=%d root_entries=%d' % (bps, spc, rsvd, fats, roots))
print('total_sectors=%d sectors_per_fat=%d' % (total, spf))
print('boot_signature=%s' % image[510:512].hex())
print('image_bytes=%d' % len(image))
if total * bps == len(image):
    print('image is exactly as long as the BPB says')
if image[:512] == boot:
    print('sector 0 is bin/boot.bin')
if image[512:512 + len(kernel)] == kernel:
    print('kernel.bin from sector 1')
if not any(image[512 + len(kernel):rsvd * bps]):
    print('zeroes from the end of kernel.bin up to sector %d' % rsvd)
fat = [image[(rsvd + i * spf) * bps:(rsvd + (i + 1) * spf) * bps] for i in range(fats)]
root_sector = rsvd + fats * spf
root_sectors = (roots * 32 + bps - 1) // bps
data_sector = root_sector + root_sectors
clusters = (total - data_sector) // spc
print('fat_sectors=%s root_sector=%d data_sector=%d clusters=%d' % (','.join(str(rsvd + i * spf) for i in range(fats)), root_sector, data_sector, clusters))
print('fat_type=%s' % ('FAT12' if clusters < 4085 else 'FAT16' if clusters < 65525 else 'FAT32'))
if (total - data_sector) % spc == 0:
    print('the data area is whole clusters')
if spf * bps // 2 >= clusters + 2:
    print('each FAT holds an entry for every cluster')
if all(f == fat[0] for f in fat):
    print('FAT copies equal')
if not any(fat[0][2 * (clusters + 2):]):
    print('no FAT entry past cluster %d' % (clusters + 1))
root = image[root_sector * bps:data_sector * bps]
slot0 = root[:32]
print('slot0 name=%r attr=%#x cluster=%d size=%d' % (slot0[:11].decode('latin-1'), slot0[11], struct.unpack_from('<H', slot0, 26)[0], struct.unpack_from('<I', slot0, 28)[0]))
labels = sum(1 for i in range(0, len(root), 32) if root[i] not in (0, 0xE5) and root[i + 11] & 0x3F == 0x08)
print('label_entries=%d' % labels)
EOF
check "BPB: sector, cluster, reserved, FAT and root geometry of config.mk" "$OUT/layout.txt" \
    "bytes_per_sector=$SECTOR sectors_per_cluster=$SPC reserved=$RES fats=2 root_entries=$ROOT" line
check "BPB: total sectors and sectors per FAT of config.mk" "$OUT/layout.txt" "total_sectors=$TOTAL sectors_per_fat=$SPF" line
check "boot sector signature 55 AA"                   "$OUT/layout.txt" "boot_signature=55aa" line
check "image is TOTAL_SECTORS sectors long"           "$OUT/layout.txt" "image_bytes=$IMAGE_BYTES" line
check "image is as long as the BPB's volume"          "$OUT/layout.txt" "image is exactly as long as the BPB says" line
check "sector 0 is bin/boot.bin"                      "$OUT/layout.txt" "sector 0 is bin/boot.bin" line
check "kernel.bin from sector 1"                      "$OUT/layout.txt" "kernel.bin from sector 1" line
check "kernel area padded with zeroes to the FATs"    "$OUT/layout.txt" "zeroes from the end of kernel.bin up to sector $RES" line
check "FATs, root and data where the sizes put them"  "$OUT/layout.txt" \
    "fat_sectors=$RES,$((RES + SPF)) root_sector=$ROOT_SECTOR data_sector=$DATA_SECTOR clusters=$CLUSTERS" line
check "FAT16 by its cluster count"                    "$OUT/layout.txt" "fat_type=FAT16" line
check "data area is whole clusters"                   "$OUT/layout.txt" "the data area is whole clusters" line
check "each FAT holds every cluster's entry"          "$OUT/layout.txt" "each FAT holds an entry for every cluster" line
check "FAT copies equal"                              "$OUT/layout.txt" "FAT copies equal" line
check "no FAT entry past the last cluster"            "$OUT/layout.txt" "no FAT entry past cluster $((CLUSTERS + 1))" line
check "root slot 0: the label RORTHOX, no cluster, size 0" "$OUT/layout.txt" \
    "slot0 name='RORTHOX    ' attr=0x8 cluster=0 size=0" line
check "one label entry in the root"                   "$OUT/layout.txt" "label_entries=1" line
fsck_clean "fsck.fat finds nothing on bin/os.bin as built" bin/os.bin "$CLUSTERS" "$OUT/fsck-image.log"

echo "image-layout: against mkfs.fat"
REF="$OUT/mkfs.img"
truncate -s "$IMAGE_BYTES" "$REF"
if "${MKFS_FAT:-mkfs.fat}" -a -F 16 -S "$SECTOR" -s "$SPC" -R "$RES" -f 2 -r "$ROOT" -h 0 -M 0xF8 -n RORTHOX \
        --mbr=no --invariant "$REF" > "$OUT/mkfs.log" 2>&1; then
    python3 - "$REF" bin/os.bin "$SECTOR" "$RES" "$SPF" "$ROOT_SECTOR" > "$OUT/mkfs.txt" 2>&1 << 'EOF' || true
import sys
ref, image = (open(p, 'rb').read() for p in sys.argv[1:3])
sector, res, spf, root = (int(a) for a in sys.argv[3:7])
print('mkfs_bytes=%d' % len(ref))
# Bytes 11-61: BPB and extended BPB. 24-27 are the CHS sectors/track and heads, 39-42 the volume ID.
diff = [i for i in range(11, 62) if ref[i] != image[i]]
print('bpb differs at: %s' % ' '.join(str(i) for i in diff))
if all(24 <= i <= 27 or 39 <= i <= 42 for i in diff):
    print('same BPB but for CHS and volume ID')
if all(ref[s * sector:s * sector + 4] == image[s * sector:s * sector + 4] for s in (res, res + spf)):
    print('same FAT starts')
if ref[root * sector:root * sector + 12] == image[root * sector:root * sector + 12]:
    print('same label entry')
EOF
else
    echo "mkfs.fat failed, see $OUT/mkfs.log" > "$OUT/mkfs.txt"
fi
sed -n 's/^bpb differs/  mkfs.fat BPB differs/p' "$OUT/mkfs.txt"
check "mkfs.fat image as long as bin/os.bin"          "$OUT/mkfs.txt" "mkfs_bytes=$IMAGE_BYTES" line
check "mkfs.fat BPB the same but for CHS and volume ID" "$OUT/mkfs.txt" "same BPB but for CHS and volume ID" line
check "mkfs.fat FATs where bin/os.bin has them"       "$OUT/mkfs.txt" "same FAT starts" line
check "mkfs.fat label entry where bin/os.bin has it"  "$OUT/mkfs.txt" "same label entry" line
fsck_clean "fsck.fat: the mkfs.fat image has the same $CLUSTERS clusters" "$REF" "$CLUSTERS" "$OUT/fsck-mkfs.log"
rm -f "$REF"

echo "image-layout: a one-byte file"
cp bin/os.bin "$OUT/one.img"
printf 'x' > "$OUT/one.txt"
{
    used() { python3 -c 'import struct, sys
fat, clusters, sector = int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
d = open(sys.argv[1], "rb").read(fat * sector + 2 * (clusters + 2))
print(sum(1 for c in range(2, clusters + 2) if struct.unpack_from("<H", d, fat * sector + 2 * c)[0]))' "$1" "$RES" "$CLUSTERS" "$SECTOR"; }
    before=$(used "$OUT/one.img")
    mcopy -i "$OUT/one.img" "$OUT/one.txt" ::ONE.TXT
    $FATIMG entry "$OUT/one.img" ONE.TXT | grep -E '^(size|chain)='
    $FATIMG entry "$OUT/one.img" ONE.TXT | grep -qE '^chain=[0-9]+$' && echo "chain of one cluster"
    $FATIMG info "$OUT/one.img" | grep '^cluster_bytes='
    echo "clusters_taken=$(($(used "$OUT/one.img") - before))"
} > "$OUT/one.txt.log" 2>&1 || true
check "ONE.TXT is 1 byte"                             "$OUT/one.txt.log" "size=1" line
check "ONE.TXT has a one-cluster chain"               "$OUT/one.txt.log" "chain of one cluster" line
check "a cluster is SECTORS_PER_CLUSTER sectors"      "$OUT/one.txt.log" "cluster_bytes=$CLUSTER_BYTES" line
check "the image has one more cluster in use"         "$OUT/one.txt.log" "clusters_taken=1" line
fsck_clean "fsck.fat finds nothing with ONE.TXT"      "$OUT/one.img" "$CLUSTERS" "$OUT/fsck-one.log"
rm -f "$OUT/one.img"

# names <first> <count> <dir>: empty files G<first>.TXT ... in <dir> (8.3, upper case: no long names).
names() {
    mkdir -p "$3"
    for ((i = $1; i < $1 + $2; i++)); do : > "$3/$(printf 'G%03d.TXT' "$i")"; done
}

echo "image-layout: root capacity through mtools"
cp bin/os.bin "$OUT/mtools-root.img"
USED0=$($FATIMG slots bin/os.bin | grep -c ' used ')
names 1 $((FILES - USED0)) "$OUT/rootfill"
{
    mcopy -i "$OUT/mtools-root.img" "$OUT"/rootfill/* :: && echo "fill files copied"
    echo "root_files=$($FATIMG slots "$OUT/mtools-root.img" | grep -c ' used ')"
    : > "$OUT/LAST.TXT"
    if mcopy -i "$OUT/mtools-root.img" "$OUT/LAST.TXT" :: > "$OUT/mcopy-last.log" 2>&1; then
        echo "one file too many was copied"
    else
        echo "one file too many was refused"
    fi
    mdir -i "$OUT/mtools-root.img" ::LAST.TXT > /dev/null 2>&1 || echo "LAST.TXT not in the root"
} > "$OUT/mtools-root.txt" 2>&1 || true
check "mtools: the root filled up next to shell.elf, blank.elf and the label" "$OUT/mtools-root.txt" "fill files copied" line
check "mtools: the root holds every slot but the label's" "$OUT/mtools-root.txt" "root_files=$FILES" line
check "mtools: one file too many is refused"          "$OUT/mtools-root.txt" "one file too many was refused" line
check "mtools: that file is not in the root"          "$OUT/mtools-root.txt" "LAST.TXT not in the root" line
fsck_clean "fsck.fat finds nothing with a full root"  "$OUT/mtools-root.img" "$CLUSTERS" "$OUT/fsck-mtools-root.log"
rm -f "$OUT/mtools-root.img"

echo "image-layout: root capacity through the kernel"
# One slot left: shell.elf, blank.elf, FILETEST.ELF, SCRATCH.TXT and fillers up to all but two slots. fullroot
# creates F00.TXT (the last slot) and gets -ENOSPC for F01.TXT.
IMG="$OUT/kernel-root.img"
cp bin/os.bin "$IMG"
printf 'const' > "$OUT/scratch.txt"
names 1 $((FILES - 1 - USED0 - 2)) "$OUT/rootfill2"
{
    mcopy -i "$IMG" "$PROGRAM" ::FILETEST.ELF && mcopy -i "$IMG" "$OUT/scratch.txt" ::SCRATCH.TXT &&
        mcopy -i "$IMG" "$OUT"/rootfill2/* :: && echo "root_files=$($FATIMG slots "$IMG" | grep -c ' used ')"
} > "$OUT/kernel-root-before.txt" 2>&1 || true
check "kernel: one slot free in the root before the boot" "$OUT/kernel-root-before.txt" "root_files=$((FILES - 1))" line

qemu_start "$IMG" "$OUT/boot"
if grep -qx "root_files=$((FILES - 1))" "$OUT/kernel-root-before.txt" && wait_shell "$BOOT_TIMEOUT"; then
    run_program "filetest.elf fullroot" "$RUN_TIMEOUT" || true
    cp "$Q_RUN_LOG" "$OUT/fullroot.log"
    echo "status=$Q_STATUS" > "$OUT/fullroot-status.txt"
    after=none
    if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT"; then after=$Q_STATUS; fi
    echo "status=$after" > "$OUT/after-status.txt"
fi
qemu_stop || true
tap_check "kernel: fullroot passed"                   "$OUT/fullroot.log"
check "kernel: filetest fullroot exited with status 0" "$OUT/fullroot-status.txt" "status=0" line
check "kernel: blank.elf runs afterwards from the full volume" "$OUT/after-status.txt" "status=0" line
grep -x '# fullroot created [0-9]*' "$OUT/fullroot.log" > "$OUT/fullroot-created.txt" 2> /dev/null || true
check "kernel: the last slot's file created, the next one refused" "$OUT/fullroot-created.txt" "# fullroot created 1" line
check "no kernel panic"                               "$OUT/boot/debugcon.log" "$Q_PANIC" absent
{
    echo "root_files=$($FATIMG slots "$IMG" | grep -c ' used ')"
    mdir -i "$IMG" ::F00.TXT > /dev/null 2>&1 && echo "F00.TXT in the root"
    mdir -i "$IMG" ::F01.TXT > /dev/null 2>&1 || echo "F01.TXT not in the root"
    [ "$(mtype -i "$IMG" ::SCRATCH.TXT)" = "const+root" ] && echo "SCRATCH.TXT as written"
} > "$OUT/kernel-root.txt" 2>&1 || true
check "kernel: the root holds every slot but the label's" "$OUT/kernel-root.txt" "root_files=$FILES" line
check "kernel: F00.TXT created"                       "$OUT/kernel-root.txt" "F00.TXT in the root" line
check "kernel: F01.TXT not created"                   "$OUT/kernel-root.txt" "F01.TXT not in the root" line
check "kernel: SCRATCH.TXT written in a full root"    "$OUT/kernel-root.txt" "SCRATCH.TXT as written" line
fsck_clean "fsck.fat finds nothing after the kernel filled the root" "$IMG" "$CLUSTERS" "$OUT/fsck-kernel-root.log"
rm -f "$IMG"

check_image_unchanged
finish image-layout
