#!/usr/bin/env bash
#
# Creating files with long names: create, truncate and append through the internal extended open
# (file_open_policy(..., FILE_OPEN_EXTENDED); no syscall uses it yet). Host checks of the real fat16.c,
# file.c and friends on the image disk model (scripts/tests/host/fat-image.c), built with
# AddressSanitizer and UndefinedBehaviorSanitizer (any report fails the check).
#
# The images come from scripts/tests/lib/vfat-write-fixtures.py (mkfs.fat, mtools, records packed there,
# the long-name records proved equal to mtools' own); positions, counts and answers come from the layout
# rules, not from the code.
#
# scripts/tests/host/fat-vfat-write.c create, a 255-character name (20 long-name records and the alias,
# 21 slots; 251 characters in a subdirectory) in six layouts: an empty root, the full directory DIR
# that has to grow (512-byte and 2 KiB clusters), a root with exactly 21 free slots (the new end mark has
# no slot), a root with 21 deleted long-name slots (reused), an empty root with a deleted record right
# behind the new name (the end mark replaces it). In each:
#   - the records written are the expected bytes in the expected slots, the file reads back, appends,
#     truncates and remounts;
#   - every long-name record is durable before the short entry is first written, in every crash cut of
#     every write and flush (every subset of the pending sectors) a live short entry has all its records,
#     a directory never ends in a cluster that wasn't zeroed and linked first;
#   - every allocation, disk read, write and flush failing in turn: nothing is written before the first
#     write, nothing is left allocated, later changes are refused after a failed write.
# scripts/tests/host/fat-vfat-write.c cases: names of every kind, a live record behind an end mark, an
# orphan long name, a full and a short root, a long name the kernel can't use (damaged, non-ASCII,
# reserved attribute bits: the alias reads and doesn't write), a read-only parent, a creation parent
# record without a cluster, a reservation gone stale before the directory is extended, a drive that ends
# inside the directory, and the legacy open (results, write and flush counts, every byte changed).
# Then, independently of the kernel: fsck.fat -n finds every image the kernel left clean (exit 0 and only
# the two normal lines), mtools lists the names and reads the contents, and every crash state is one
# fsck.fat can only call orphaned long-name parts or a lost cluster (never a damaged directory), exactly
# clean once the short entry is live.
#
# Env: HOST_CC=cc   HOST_OPT=-O0 (the host checks' optimization)   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
. ./scripts/qemu-lib.sh   # only for check() and finish()
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-vfat-write
FX="$OUT/fixtures"
mkdir -p "$OUT"
[ -f bin/os.bin ] || { echo "fat-vfat-write: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FX" "$OUT"/run-* "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log

echo "fat-vfat-write: fixtures"
if python3 -B scripts/tests/lib/vfat-write-fixtures.py "$FX" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built" "$OUT/fixtures.txt" "built" line

echo "fat-vfat-write: host check"
CFLAGS=(-std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -rdynamic -w -fsanitize=address,undefined -fno-sanitize-recover=all
        -I kernel -I build/config -I scripts/tests/host)
KERNEL_FILES=(kernel/fs/pparser.c kernel/fs/file.c kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c)
build_status=ok
"$HOST_CC" "${CFLAGS[@]}" scripts/tests/host/fat-vfat-write.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
    "${KERNEL_FILES[@]}" -o "$OUT/host-write" > "$OUT/host-build.log" 2>&1 || build_status="build failed"
if [ "$build_status" != ok ]; then
    echo "  host build: $build_status"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "$build_status" > "$OUT/host-build.txt"
check "host check built" "$OUT/host-build.txt" "ok" line

export ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1
# <tag> <image> <mode> <expected records>: every run exports its crash states for fsck.fat.
RUNS=("root empty.img 0 expected.bin"
      "dir512 grow1.img 1 expected-growth.bin"
      "dir2k grow4.img 1 expected-growth.bin"
      "rootend empty.img 2 expected.bin"
      "reuse empty.img 3 expected.bin"
      "enddirt empty.img 4 expected.bin")
pids=()
for run in "${RUNS[@]}"; do
    read -r tag image mode records <<< "$run"
    mkdir -p "$OUT/run-$tag"
    ( if "$OUT/host-write" create "$FX/$image" "$OUT/run-$tag" "$mode" "$FX/$records" export > "$OUT/create-$tag.log" 2>&1; then s=0; else s=$?; fi
      echo "exit=$s" > "$OUT/create-$tag-status.txt" ) &
    pids+=($!)
done
mkdir -p "$OUT/run-cases"
if "$OUT/host-write" cases "$FX" "$OUT/run-cases" > "$OUT/cases.log" 2>&1; then s=0; else s=$?; fi
echo "exit=$s" > "$OUT/cases-status.txt"
for pid in "${pids[@]}"; do wait "$pid" || true; done

describe() {
    case "$1" in
        root) echo "empty root" ;;
        dir512) echo "directory with 512-byte clusters, grown" ;;
        dir2k) echo "directory with 2 KiB clusters, grown" ;;
        rootend) echo "root with exactly 21 free slots" ;;
        reuse) echo "root with 21 deleted long-name slots" ;;
        enddirt) echo "root with a deleted record behind the new name" ;;
    esac
}
for run in "${RUNS[@]}"; do
    read -r tag image mode records <<< "$run"
    echo "fat-vfat-write: $(describe "$tag")"
    sed 's/^/  /' "$OUT/create-$tag.log" | head -n 40 || true
    check "$(describe "$tag"): host check exited with status 0" "$OUT/create-$tag-status.txt" "exit=0" line
    check "$(describe "$tag"): every case, crash state and failure position passed" "$OUT/create-$tag.log" \
        "fat-vfat-write create mode $mode ($(( $(od -An -tu1 -j13 -N1 "$FX/$image") * 512 ))-byte clusters): 0 failed" line
    check "$(describe "$tag"): the failure sweep ran" "$OUT/create-$tag.log" "swept: 6 allocations, " present
done
echo "fat-vfat-write: the other cases"
sed 's/^/  /' "$OUT/cases.log" | head -n 40 || true
check "cases: host check exited with status 0" "$OUT/cases-status.txt" "exit=0" line
check "cases: every case passed" "$OUT/cases.log" "fat-vfat-write cases: 32 cases, 0 failed" line
# The legacy open must go on doing exactly what it did: results, write and flush counts, and every byte it
# changes (recorded on the code before the extended create existed).
grep '^legacy ' "$OUT/cases.log" > "$OUT/legacy.txt" || true
check "legacy open: results" "$OUT/legacy.txt" "legacy results 14 14 -2 -10" line
check "legacy open: 17 writes, 15 flushes" "$OUT/legacy.txt" "legacy disk writes 17 flushes 15" line
check "legacy open: 65 bytes changed, all as recorded" "$OUT/legacy.txt" "legacy changed 65 bytes hash f6f477aa0a635f7e" line

echo "fat-vfat-write: fsck.fat and mtools on the images the kernel left"
clusters_of() { awk -F'\t' -v n="$1" '$1 == n { print $2 }' "$FX/fsck.txt"; }
for image in empty.img grow1.img grow4.img readonly.img; do
    fsck_clean "fsck.fat: $image is clean" "$FX/$image" "$(clusters_of "$image")" "$OUT/fsck-${image%.img}.log"
done
long_root=$(printf 'n%.0s' $(seq 251)).txt
long_dir=$(printf 'n%.0s' $(seq 247)).txt
for run in "${RUNS[@]}"; do
    read -r tag image mode records <<< "$run"
    clusters=$(clusters_of "$image")
    list=::; name=$long_root; extra=0
    if [ "$mode" = 1 ]; then list=::DIR; name=$long_dir; fi
    for stage in created appended truncated; do
        img="$OUT/run-$tag/$stage.img"
        [ -f "$img" ] || img="$OUT/missing.img"
        fsck_clean "$(describe "$tag"): fsck.fat finds the $stage image clean" "$img" "$clusters" "$OUT/fsck-$tag-$stage.log"
        mdir -b -a -i "$img" "$list" > "$OUT/mdir-$tag-$stage.txt" 2> /dev/null || true
        check "$(describe "$tag"): mdir lists the long name in the $stage image" "$OUT/mdir-$tag-$stage.txt" "$name" present
        want=; [ "$stage" = appended ] && want=abc
        if mtype -i "$img" "$list/$name" > "$OUT/mtype-$tag-$stage.bin" 2> /dev/null; then :; else echo "mtype failed" > "$OUT/mtype-$tag-$stage.bin"; fi
        printf '%s' "$want" | cmp -s - "$OUT/mtype-$tag-$stage.bin" && echo ok > "$OUT/content-$tag-$stage.txt" || echo "wrong content" > "$OUT/content-$tag-$stage.txt"
        check "$(describe "$tag"): mtype reads ${want:-an empty file} from the $stage image" "$OUT/content-$tag-$stage.txt" "ok" line
    done
    if [ "$mode" = 1 ]; then
        # DIR held 2 * (records per cluster) slots, '.' and '..' among them: mdir lists one record more than before.
        per=$(( $(od -An -tu1 -j13 -N1 "$FX/$image") * 16 ))
        echo "$(mdir -b -a -i "$OUT/run-$tag/created.img" ::DIR 2> /dev/null | wc -l)" > "$OUT/count-$tag.txt"
        check "$(describe "$tag"): mdir lists $((2 * per - 1)) records of the grown directory" "$OUT/count-$tag.txt" "$((2 * per - 1))" line
    fi
    states=$(python3 -B scripts/tests/lib/vfat-write-crash-states.py "$OUT/run-$tag" "$OUT/run-$tag/cuts.txt" "$clusters" "$tag" 2>&1) || true
    echo "$states" > "$OUT/crash-$tag.txt"
    echo "  $(head -n 1 "$OUT/crash-$tag.txt")"
    check "$(describe "$tag"): fsck.fat finds nothing but orphaned long-name parts and lost clusters in every crash state, nothing at all once the file is live" \
        "$OUT/crash-$tag.txt" "$tag: crash states ok" line
done
for image in names legacy readonly; do
    clusters=$(clusters_of empty.img)
    img="$OUT/run-cases/$image.img"
    [ -f "$img" ] || img="$OUT/missing.img"
    fsck_clean "fsck.fat: the $image image is clean" "$img" "$clusters" "$OUT/fsck-cases-$image.log"
done
# What the extended create wrote into the root, read back by mtools.
for entry in 'FOO.TXT' 'Mixed.txt' 'lower.txt' 'nnnnnnnnn.txt' 'nnnnnnnnnnnnnnnnnnnnnn.txt' 'Parent/New child.txt'; do
    mtype -i "$OUT/run-cases/names.img" "::$entry" > "$OUT/names-content.bin" 2> /dev/null || echo "mtype failed" > "$OUT/names-content.bin"
    printf 'hello!' | cmp -s - "$OUT/names-content.bin" && echo ok > "$OUT/names-check.txt" || echo "wrong content" > "$OUT/names-check.txt"
    check "names: mtype reads hello! from '$entry'" "$OUT/names-check.txt" "ok" line
done
mdir -b -a -i "$OUT/run-cases/names.img" :: > "$OUT/names-list.txt" 2> /dev/null || true
for entry in 'Mixed.txt' 'lower.txt'; do
    check "names: mdir shows the long name '$entry' as written" "$OUT/names-list.txt" "$entry" present
done

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
if [ "$failures" -ne 0 ]; then
    echo "fat-vfat-write: $failures check(s) failed" >&2
    exit 1
fi
echo "fat-vfat-write: all checks passed"
