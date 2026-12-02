#!/usr/bin/env bash
#
# The FAT sector cache: fat16.c keeps the last sector of the first FAT it read and serves FAT
# entry lookups in that sector from it. Host check (scripts/tests/host/fat-cache.c) of the real
# file.c, pparser.c, fat16.c and streamer.c on the image disk model (scripts/tests/host/
# fat-image.c), with bin/os.bin as the disk; it counts every physical sector read:
#
#   - 1024 lookups of the 256 entries of one FAT sector read that sector once and nothing else;
#     a 520-cluster file read reads each FAT sector at most once per run of its links in it,
#     and never the second FAT;
#   - a lookup in another sector reads that one (A, B, A: three reads, right values); a chain
#     whose every link changes FAT sector reads back in its order;
#   - after a failed sector read (the lookup returns the read's error) the next lookup reads its
#     sector again, whichever it is;
#   - after a write of the first FAT the next lookup reads the sector and sees the new value,
#     and it still does after the second copy is written and flushed; files rewritten after a
#     warm read, and a file written with two calls on one handle, read back, and the two FATs
#     agree on the media;
#   - a failed write or flush, and every write preparation, drop the cache;
#   - write preparation compares the copies on the disk, so a warm first-FAT sector never hides
#     a difference (either copy changed behind the cache gives -EIO, a file write is refused).
#
# Built with AddressSanitizer. Env: HOST_CC=cc
#      HOST_OPT=-O0 (the host check's optimization)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
host_begin fat-cache

echo "fat-cache: host check of the FAT sector cache"
host_check check $HOST_ASAN -- scripts/tests/host/fat-cache.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/vfat.c -- bin/os.bin
check "host check: every case passed"  "$HOST_LOG"  "fat-cache host check: 0 of 6 cases failed" line
host_cases "host check" checks "one read per sector" "eviction" "failed fill" "both copies" "uncertain write" "preparation"

host_end
