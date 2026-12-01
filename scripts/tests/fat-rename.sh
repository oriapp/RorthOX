#!/usr/bin/env bash
#
# Renaming and moving files and directories in the FAT code (fat16_rename, reached through
# file_rename in the VFS; no system call reaches it yet, so there is no QEMU part). A host check of
# the real file.c, pparser.c, fat16.c, vfat.c and the handle table on the image disk model
# (scripts/tests/host/fat-image.c), built with AddressSanitizer and UndefinedBehaviorSanitizer (any
# report fails the check).
#
# scripts/tests/lib/rename-image.py makes the image with mtools (bin/os.bin plus: the volume label
# RORTHOX, a short and a long named file, a read-only file, nested directories d/inner/deep, a
# directory with a long name, a directory full/ with 62 files (its one cluster is full), a read-only
# directory with a file, a directory with a file for an open handle, every free cluster filled
# with 0xA5) and, after the run, inspects the exported image from outside with mtools and raw reads.
#
# scripts/tests/host/fat-rename.c:
#   - the path syntax (both paths, before any disk access), the order of the refusals (a missing or
#     label source, an existing destination by short, long, alias or case, file and directory, read-only
#     objects and parents, files and directories held open) all writing nothing and leaking nothing;
#   - the same record as source and destination (case-only included) is 0 and writes nothing;
#   - a directory into itself or into anything below it is -EINVARG, by cluster (the alias, case
#     variants, two levels deep), never by comparing the text of the paths;
#   - 14 damaged images (full root, an orphan long name, a bad checksum, wrong `.` and `..`
#     records, loops in the directory tree): -ENOSPC or -EIO or -EINVARG, no hang;
#   - every allocation, write and flush failing in turn: the error is returned, later changes are
#     refused, and the durable image and every crash cut keep the rules: never two live names, a
#     live destination means the source is gone (its long-name records too) and, for a directory
#     moved to another parent, its `..` is new; the chain and the dot records are never touched;
#   - the order of the writes (destination long-name records first, then the source's short
#     record, its long-name records, the `..` word, the destination's short record last);
#   - a directory moved over a growth (full/): the new cluster, the links in both FATs;
#   - a file held open for append keeps working after its directory moved.
# Then independently of the kernel: rename-image.py checks the exported image against the moves
# (old slots 0xE5, record bytes kept, chains equal, `..` right, FAT 2 = FAT 1, no other cluster
# changed, contents with mtype, names with mdir), and fsck.fat -n finds it clean. Two stop states the
# host check exports (new names written and the old one live, the old name gone and the new short
# record not written) are exactly the ones fsck.fat reports (exit 1, only the orphan long name and,
# for the second, the 2 lost clusters).
#
# Needs python3, mtools, fsck.fat. Env: HOST_CC=cc   HOST_OPT=-O0 (the host check's optimization)
# FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
. ./scripts/qemu-lib.sh   # only for check() and finish()
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-rename
FIX="$OUT/fixtures"
IMAGE_TOOL=scripts/tests/lib/rename-image.py
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f build/config/rorthox-config.h ] || { echo "fat-rename: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FIX"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log "$OUT"/*.img* "$OUT"/*.diag

echo "fat-rename: fixtures"
if python3 -B "$IMAGE_TOOL" make "$FIX" bin/os.bin > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=before.img; clusters=0; }
fsck_clean "fsck.fat: the fixture is clean" "$FIX/$image" "$clusters" "$OUT/fsck-fixture.log"

echo "fat-rename: host check"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/fat-rename.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/isr80h/fs.c kernel/task/process.c kernel/fs/file.c kernel/fs/pparser.c kernel/fs/fat/fat16.c \
        kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
        -Wl,--gc-sections -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 timeout 300 \
            "$OUT/host-check" "$FIX/$image" "$OUT/host-export.img" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    grep -v '^FAIL' "$OUT/host-check.log" | tail -n 12 | sed 's/^/  /' || true
    grep -m 20 -E '^FAIL|ERROR|runtime error' "$OUT/host-check.log" | sed 's/^/  /' || true
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
grep -E "^rename host check: [1-9][0-9]* checks, 0 failed$" "$OUT/host-check.log" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
check "host check: no failed check line" "$OUT/host-check.log" "FAIL " absent

echo "fat-rename: the exported image, from outside"
if python3 -B "$IMAGE_TOOL" check "$OUT/host-export.img" "$FIX/$image" > "$OUT/host-inspect.log" 2>&1; then
    echo done > "$OUT/host-inspect.txt"
else
    echo failed > "$OUT/host-inspect.txt"
fi
grep -v '^ok' "$OUT/host-inspect.log" | sed 's/^/  /' || true
check "mtools and raw reads: moved, kept and freed as expected" "$OUT/host-inspect.txt" "done" line
check "inspection: no FAIL line" "$OUT/host-inspect.log" "FAIL " absent
grep -E "^inspection: [1-9][0-9]* ok, 0 FAIL$" "$OUT/host-inspect.log" > "$OUT/host-inspect-summary.txt" 2> /dev/null || true
check "inspection: made its checks, none failed" "$OUT/host-inspect-summary.txt" "ok, 0 FAIL"
fsck_clean "fsck.fat: the image after the moves is clean" "$OUT/host-export.img" "$clusters" "$OUT/fsck-export.log"
# The stop states exported by the host check. fsck.fat reports exactly the findings written down here.
printf '%s\n' 'Orphaned long file name part "Moved with a long name"' '  Auto-deleting.' '' 'Leaving filesystem unchanged.' > "$OUT/staged.diag"
printf '%s\n' 'Orphaned long file name part "Moved with a long name"' '  Auto-deleting.' 'Reclaimed 2 unused clusters (4096 bytes).' '' 'Leaving filesystem unchanged.' > "$OUT/lost.diag"
fsck_expect "fsck.fat: new long names written, old name live: only the orphan new names, exit 1" "$OUT/host-export.img.staged" "$clusters" 1 \
    "$OUT/fsck-staged.log" "$OUT/staged.diag"
fsck_expect "fsck.fat: old name gone, new short record not written: the orphan names and the 2 lost clusters, exit 1" "$OUT/host-export.img.lost" "$clusters" 1 \
    "$OUT/fsck-lost.log" "$OUT/lost.diag"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
if [ "$failures" -ne 0 ]; then
    echo "fat-rename: $failures check(s) failed" >&2
    exit 1
fi
echo "fat-rename: all checks passed"
