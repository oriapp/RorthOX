#!/usr/bin/env bash
#
# File writes keep the chain they checked: a handle checks its file's cluster chain once and
# then knows its length and last cluster, and keeps the cluster it wrote last, so a run of small
# writes doesn't walk the chain again. Host check (scripts/tests/host/fat-write-cursor.c) of the
# real file.c, pparser.c, fat16.c and streamer.c on the image disk model (scripts/tests/host/
# fat-image.c), with bin/os.bin as the disk and a file whose every cluster is in another FAT
# sector, so each link followed is one sector read:
#
#   - 64-byte writes over an 8-cluster file follow at most one link per cluster and use no heap;
#     growing a file by 64-byte writes or appends follows no link and takes at most 16 bytes of
#     heap per new cluster;
#   - a handle whose file another handle truncated and rewrote, or grew, writes to the file's new
#     clusters; two appenders taking turns each append at the current end; a peer's write that
#     keeps the size doesn't cost an appender a walk of the chain;
#   - a write one cluster too big for the free space gives -ENOSPC and changes no sector, no
#     heap and no position; a FAT read that fails before any data is written leaves the
#     position and the bytes; a FAT read that fails in the middle of an overwrite gives -EIO,
#     keeps the position, leaves the bytes written before it and turns writes off; a failed FAT
#     or directory write leaves the position and the size, also for a reader in the last
#     cluster when the directory write fails after the new cluster was linked;
#   - the order on the disk stays: data, flush, the new clusters in each FAT, flush after each,
#     the old last cluster's link in each FAT, flush after each, the directory entry, flush.
#
# Every case that ends with a valid volume exports it, and fsck.fat must find nothing on it.
# Built with AddressSanitizer. Env: HOST_CC=cc
#      HOST_OPT=-O0 (the host check's optimization)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
host_begin fat-write-cursor
rm -f "$OUT"/*.img

echo "fat-write-cursor: host check of file writes"
host_check check $HOST_ASAN -- scripts/tests/host/fat-write-cursor.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- bin/os.bin "$OUT"
check "host check: every case passed"  "$HOST_LOG"  "fat-write-cursor host check: 0 of 8 cases failed" line
host_cases "host check" checks "overwrite" "growth" "peer truncate" "two appenders" "same size" "no space" "failed write" "order"

CLUSTERS=$(python3 -c 'import struct,sys
b = open(sys.argv[1], "rb").read(64)
bps, spc, res, fats, root, small, _, spf = struct.unpack_from("<HBHBHHBH", b, 11)
total = small or struct.unpack_from("<I", b, 32)[0]
print((total - res - fats * spf - root * 32 // bps) // spc)' bin/os.bin)
for c in overwrite growth peer-truncate two-appenders same-size no-space order; do
    if [ -f "$OUT/$c.img" ]; then
        fsck_clean "fsck.fat: the $c image is clean" "$OUT/$c.img" "$CLUSTERS" "$OUT/fsck-$c.log"
    else
        echo "no image" > "$OUT/fsck-$c.txt"
        check "fsck.fat: the $c image is clean" "$OUT/fsck-$c.txt" "exported" line
    fi
done
rm -f "$OUT"/*.img

host_end
