#!/usr/bin/env bash
#
# Read cursors: fat16.c remembers, per open file, the cluster of the last read, so sequential
# reads and forward seeks walk the FAT chain only from there. Host check (scripts/tests/host/
# fat-cursor.c) of the real file.c, pparser.c, fat16.c and streamer.c on the image disk model
# (scripts/tests/host/fat-image.c), with bin/os.bin plus a fragmented 16-cluster FRAG.BIN as the
# disk. Its clusters alternate between two FAT sectors, so each link walked reads one FAT sector:
#
#   - the whole file read with file_read or fread, 1 or 4096 bytes per call, walks at most 15
#     links (one per cluster boundary), not one walk from the first cluster per call;
#   - reads that end exactly at a cluster boundary, start at one or cross one give the right
#     bytes and walk at most one link for the next cluster;
#   - forward seeks walk only from the last cluster read, backward seeks (file_seek, fseek) read
#     the right bytes, two open files each keep their place;
#   - every refused seek leaves the position and the cursor as they were;
#   - a read whose n-th disk read fails (every n, FAT and data sectors): file_read keeps its
#     position, fread the items read before it; the retry reads the right bytes and walks only
#     from the last cluster read;
#   - a file truncated and written again elsewhere through another handle, with poison in its
#     old clusters: readers see end of file, then the new bytes at their old position;
#   - with the chain looped back to its start and a size past the longest chain the volume can
#     have, a read in the cluster after that gives -EIO, also with the cursor right before it.
#
# The image with FRAG.BIN and the one after the rewrite must pass fsck.fat -n (scripts/tests/lib/
# fsck-fat.sh). Built with AddressSanitizer. Env: HOST_CC=cc   FSCK_FAT=fsck.fat
#      HOST_OPT=-O0 (the host check's optimization)

set -euo pipefail
cd "$(dirname "$0")/../.."
FSCK_FAT="${FSCK_FAT:-fsck.fat}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
host_begin fat-cursor
rm -f "$OUT"/*.img

echo "fat-cursor: host check of the read cursors"
host_check check $HOST_ASAN -- scripts/tests/host/fat-cursor.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- bin/os.bin "$OUT"
check "host check: every case passed"  "$HOST_LOG"  "fat-cursor host check: 0 of 7 cases failed" line
host_cases "host check" checks "sequential reads" "cluster boundaries" "seeks" "failed seeks" "failed reads" "truncate" "looped chain"

CLUSTERS=$(sed -n 's/^clusters \([0-9]*\)$/\1/p' "$HOST_LOG")
fsck_clean "fsck.fat: the image with FRAG.BIN is clean"   "$OUT/fixture.img"   "${CLUSTERS:-unknown}" "$OUT/fsck-fixture.log"
fsck_clean "fsck.fat: the image after the rewrite is clean" "$OUT/rewritten.img" "${CLUSTERS:-unknown}" "$OUT/fsck-rewritten.log"

host_end
