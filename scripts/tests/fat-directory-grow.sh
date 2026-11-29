#!/usr/bin/env bash
#
# Directory growth: finding room for new records in a subdirectory and extending it by clusters
# (nothing calls it yet: the creation calls still use the old allocator, which never grows a
# directory). Host checks of the real fat16.c, file.c and friends on the image disk model
# (scripts/tests/host/fat-image.c), built with AddressSanitizer and UndefinedBehaviorSanitizer (any
# report fails the check).
#
# The images come from scripts/tests/lib/dir-grow-fixtures.py (mkfs.fat, mtools, records packed
# there); the expected positions, counts and answers come from the layout rules, not from the code.
#
# scripts/tests/host/fat-directory-grow.c, once per cluster size (512 bytes, 2 KiB, 64 KiB; the
# three run side by side), on a full two-cluster subdirectory with fragmented free clusters:
#   - 21 slots (the longest long-name set) go into new clusters, in the order of the free
#     clusters, never assuming physical adjacency; a set that starts in the old cluster's last 7
#     slots crosses into the new one; deleted slots across fragmented old clusters are reused;
#   - the root never grows (a full root, a root with 3 free slots asked for 4);
#   - an active orphan long-name set with no safe place around it: -EIO, nothing changes;
#   - a live record behind a 0x00 end mark: -EIO; no free cluster: -ENOSPC;
#   - the 2 MiB / 65,536-slot limit: full -> -ENOSPC, one cluster short -> one more fits, one
#     cluster over -> -EIO, the last slot free -> 1 record fits and 2 don't;
#   - reserving is write-free and allocation-free; every read of it failing leaves the output alone;
#   - extending writes the new clusters' zeros first (one flush), then links, then the old tail:
#     both FAT copies, five flushes; every write, flush and read failing in turn leaves a readable
#     chain, never an uninitialized cluster (every crash cut and pending subset is checked), and
#     refuses later changes;
#   - the old clusters, the root and other files are byte-identical after an extension.
# Then, independently of the kernel: fsck.fat -n finds the grown directories clean and mdir lists no
# record that was not there (the zeroed new clusters hold none); the images with an orphan long
# name are exactly the ones fsck.fat reports as orphaned (exit 1, "Auto-deleting", "Leaving
# filesystem unchanged").
#
# scripts/tests/host/fat-directory-grow.c lookup: a 512-byte-cluster directory of exactly 65,536
# slots reads whole (its last slot opens); one with an end mark in slot 65,537 is -EIO for every name.
#
# scripts/tests/host/fat-directory-leak.c (the heap, S8): opening files, and loading programs the way
# syscalls 6 and 7 do, from a directory grown by mtools and from directories of 2 MiB and over
# 2 MiB: every allocation made is freed again, on success, on failure and at the end of the process.
#
# Env: HOST_CC=cc   HOST_OPT=-O0 (the host checks' optimization)   FSCK_FAT=fsck.fat
#      FAT_GROW_SIZES="1 4 128" (sectors per cluster of the images to run; 128 takes about a minute)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
SIZES="${FAT_GROW_SIZES:-1 4 128}"
. ./scripts/qemu-lib.sh   # only for check() and finish()
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-directory-grow
PROGRAM=programs/blank/build/blank.elf
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "fat-directory-grow: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$OUT/fixtures"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log "$OUT"/*.img "$OUT"/*.diag

echo "fat-directory-grow: fixtures"
if python3 -B scripts/tests/lib/dir-grow-fixtures.py "$OUT/fixtures" "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built" "$OUT/fixtures.txt" "built" line

echo "fat-directory-grow: host checks"
CFLAGS=(-std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -rdynamic -w -fsanitize=address,undefined -fno-sanitize-recover=all
        -I kernel -I build/config -I scripts/tests/host)
KERNEL_FILES=(kernel/fs/pparser.c kernel/fs/file.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c)
build_status=ok
"$HOST_CC" "${CFLAGS[@]}" scripts/tests/host/fat-directory-grow.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
    kernel/fs/fat/vfat.c "${KERNEL_FILES[@]}" -o "$OUT/host-grow" > "$OUT/host-grow-build.log" 2>&1 || build_status="grow failed"
# The process stand-ins' own file layer, print() and friends are renamed so the real ones link.
if "$HOST_CC" "${CFLAGS[@]}" -Dfopen=stub_fopen -Dfopen_status=stub_fopen_status -Dfile_open_policy=stub_file_open_policy \
        -Dfstat=stub_fstat -Dfread=stub_fread -Dfseek=stub_fseek -Dfclose=stub_fclose -Dprint=stub_print \
        -c scripts/tests/host/process-host.c -o "$OUT/host-process-host.o" > "$OUT/host-leak-build.log" 2>&1; then
    "$HOST_CC" "${CFLAGS[@]}" scripts/tests/host/fat-directory-leak.c "$OUT/host-process-host.o" scripts/tests/host/fat-image.c \
        scripts/tests/host/kalloc.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c kernel/task/process.c kernel/task/task.c \
        kernel/loader/formats/elfloader.c "${KERNEL_FILES[@]}" -o "$OUT/host-leak" >> "$OUT/host-leak-build.log" 2>&1 ||
        build_status="leak failed"
else
    build_status="leak failed"
fi
if [ "$build_status" != ok ]; then
    echo "  host build: $build_status"
    head -n 10 "$OUT/host-grow-build.log" "$OUT/host-leak-build.log" | sed 's/^/  /' || true
fi
echo "$build_status" > "$OUT/host-build.txt"
check "host checks built" "$OUT/host-build.txt" "ok" line

export ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1
pids=()
for spc in $SIZES; do
    ( if "$OUT/host-grow" grow "$OUT/fixtures/base$spc.img" "$OUT/g$spc" > "$OUT/grow-$spc.log" 2>&1; then s=0; else s=$?; fi
      echo "exit=$s" > "$OUT/grow-$spc-status.txt" ) &
    pids+=($!)
done
if "$OUT/host-grow" lookup "$OUT/fixtures/lookup512.img" > "$OUT/lookup.log" 2>&1; then s=0; else s=$?; fi
echo "exit=$s" > "$OUT/lookup-status.txt"
if "$OUT/host-leak" "$OUT/fixtures/leak.img" "$PROGRAM" > "$OUT/leak.log" 2>&1; then s=0; else s=$?; fi
echo "exit=$s" > "$OUT/leak-status.txt"
for pid in "${pids[@]}"; do wait "$pid" || true; done

for spc in $SIZES; do
    echo "fat-directory-grow: $((spc * 512))-byte clusters"
    sed 's/^/  /' "$OUT/grow-$spc.log" || true
    check "$((spc * 512))-byte clusters: host check exited with status 0" "$OUT/grow-$spc-status.txt" "exit=0" line
    check "$((spc * 512))-byte clusters: every case passed" "$OUT/grow-$spc.log" "fat-directory-grow cb=$((spc * 512)): 0 failed;"
done
echo "fat-directory-grow: the 65,536-slot limit on lookup"
sed 's/^/  /' "$OUT/lookup.log" || true
check "lookup: host check exited with status 0" "$OUT/lookup-status.txt" "exit=0" line
check "lookup: TOP opens in its last slot, OVER is -EIO" "$OUT/lookup.log" "fat-directory-grow lookup: 0 failed" line
echo "fat-directory-grow: heap of the whole-directory loaders"
sed 's/^/  /' "$OUT/leak.log" || true
check "leak: host check exited with status 0" "$OUT/leak-status.txt" "exit=0" line
check "leak: nothing left allocated" "$OUT/leak.log" "fat-directory-leak host check: 0 of"

echo "fat-directory-grow: fsck.fat and mdir on the fixtures and on what the kernel grew"
[ -s "$OUT/fixtures/fsck.txt" ] || echo "missing.img	0" > "$OUT/fixtures/fsck.txt"
while IFS=$'\t' read -r image clusters; do
    fsck_clean "fsck.fat: $image is clean" "$OUT/fixtures/$image" "$clusters" "$OUT/fsck-${image%.img}.log"
done < "$OUT/fixtures/fsck.txt"
printf '%s\n' 'Orphaned long file name part "orphan name"' '  Auto-deleting.' '' 'Leaving filesystem unchanged.' > "$OUT/orphan.diag"
for spc in $SIZES; do
    clusters=$(awk -v n="base$spc.img" '$1 == n { print $2 }' "$OUT/fixtures/fsck.txt")
    per=$((spc * 16))
    for tag in grown cross; do
        image="$OUT/g$spc-$tag.img"
        [ -f "$image" ] || image="$OUT/missing.img"
        fsck_clean "$((spc * 512))-byte clusters: fsck.fat finds the $tag directory clean" "$image" "$clusters" "$OUT/fsck-g$spc-$tag.log"
        # DIR held 2 * per slots, '.' and '..' among them; "cross" had its last 7 slots deleted.
        want=$((2 * per - 2)); [ "$tag" = cross ] && want=$((want - 7))
        echo "$(mdir -b -a -i "$image" ::DIR 2> /dev/null | wc -l)" > "$OUT/mdir-g$spc-$tag.txt"
        check "$((spc * 512))-byte clusters: mdir lists $want records of the $tag directory, none from the new cluster" \
            "$OUT/mdir-g$spc-$tag.txt" "$want" line
    done
    [ "$spc" = 128 ] && continue
    for tag in orphan-end orphan-zero; do
        image="$OUT/g$spc-$tag.img"
        [ -f "$image" ] || image="$OUT/missing.img"
        fsck_expect "$((spc * 512))-byte clusters: $tag: fsck.fat reports the orphan name, exit 1" "$image" "$clusters" 1 \
            "$OUT/fsck-g$spc-$tag.log" "$OUT/orphan.diag"
    done
done

rm -f "$OUT"/fixtures/base128.img "$OUT"/g128-*.img   # 270 MiB each
[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
if [ "$failures" -ne 0 ]; then
    echo "fat-directory-grow: $failures check(s) failed" >&2
    exit 1
fi
echo "fat-directory-grow: all checks passed"
