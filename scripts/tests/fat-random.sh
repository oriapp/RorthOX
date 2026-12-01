#!/usr/bin/env bash
#
# Seeded random file operations on the real VFS and FAT code, against a model that shares no file-system code
# with it (it uses the kernel's string and memory helpers) and, at the end of every run, against mtools and fsck.fat looking at the image from outside. Host
# checks only (no QEMU): scripts/tests/host/fat-random.c is built with AddressSanitizer and
# UndefinedBehaviorSanitizer (any report fails the run) and runs on the image disk model
# (scripts/tests/host/fat-image.c).
#
# Three volumes, three fixed seeds each:
#   2k      bin/os.bin as built: 2 KiB clusters, 512 root entries (directories grow, the root never does)
#   512     a 16 MiB volume made by mkfs.fat with 512-byte clusters (16 slots per directory cluster, so every
#           directory outgrows a cluster quickly), and a file in its root that another implementation could
#           have written: the long name "Quarte~1.txt" with the short alias ZZZZZZ~7.TXT
#   legacy  the untouched old layout from scripts/tests/lib/legacy-fat-image.py (64 KiB clusters, 64 root
#           entries, no growth): the short-name file operations of the old open call run next to the
#           extended ones, and the root is filled to the last slot
#
# Every run is a ledger of operations (the host check's header says which): create, truncate, append,
# read, handles with reads, writes and seeks, unlink, mkdir, rmdir, rename and move of files and directories
# with short and long names, alias spellings and letter cases, listings, remounts, each through the old
# open policy (syscall 13) or the extended one (25), with fixed scenarios in between (a directory filled to
# its last slot, directories of long names grown over several clusters and drained from the front, a reader
# that survives a truncation and the reuse of its clusters, long names that need ~N tails). The model says
# what every call returns and what every listing and read shows. The first difference stops the run: the
# ledger is reduced to a short failing sequence (each candidate replayed on a fresh image) and printed.
# A run must also reach every operation class often enough (the coverage line of the host check; a class
# that stops being exercised fails the check), and its final image must equal what the model says when mtools
# lists it (names, short aliases, sizes, bytes by hash, read-only flags) and pass fsck.fat -n with nothing to report.
#
# Needs python3, mtools, mkfs.fat and fsck.fat. Env: HOST_CC=cc   HOST_OPT=-O0   FSCK_FAT=fsck.fat
#      FAT_RANDOM_SEEDS="1 2 3" (the seeds of every volume; more seeds, more time: one run is about 3 s)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
SEEDS="${FAT_RANDOM_SEEDS:-1 2 3}"
. ./scripts/qemu-lib.sh   # only for check()
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-random
TREE=scripts/tests/lib/fat-random-tree.py
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f build/config/rorthox-config.h ] || { echo "fat-random: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$OUT/fx" "$OUT"/*.txt "$OUT"/*.log "$OUT"/host-check "$OUT"/run-*
mkdir -p "$OUT/fx"

echo "fat-random: host check"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/fat-random.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/fs/file.c kernel/fs/pparser.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c kernel/disk/streamer.c \
        kernel/string/string.c kernel/memory/memory.c -Wl,--gc-sections -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    echo built > "$OUT/host-build.txt"
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
    echo failed > "$OUT/host-build.txt"
fi
check "host check built" "$OUT/host-build.txt" "built" line

# coverage <log> <geometry>: lists the operation classes of the coverage line that fell short of their minimum.
coverage() {
    local line geometry="$2" name value minimum missing=""
    line=$(grep -a '^coverage: ' "$1" | head -n 1 | sed 's/^coverage: //') || true
    [ -n "$line" ] || { echo "no coverage line"; return; }
    declare -A seen=()
    for item in $line; do seen[${item%%=*}]=${item#*=}; done
    for need in create=40 truncate=15 append=25 read=15 hwrite=3 hread=2 hseek=2 two_handles=2 unlink=15 mkdir=8 rmdir=2 \
                rename_file=5 move_file=5 rename_dir=4 move_dir=3 long_names=20 alias_tails=2 refusals=30 busy=2 \
                existing=5 same_record=5 legacy_ok=10 legacy_refused=1 legacy_full=1 lists=50 \
                scn_full=1 scn_cursor=1 scn_busy=1; do
        name=${need%%=*}
        minimum=${need#*=}
        value=${seen[$name]:-0}
        [ "$value" -ge "$minimum" ] || missing="$missing $name=$value(<$minimum)"
    done
    # Directories outgrowing a cluster: the growing volumes only.
    if [ "$geometry" = grow ] && [ "${seen[grown]:-0}" -lt 2 ]; then missing="$missing grown=${seen[grown]:-0}(<2)"; fi
    # The drained long directory (what catches an rmdir that looks at the first cluster only) must have run on
    # the growing volumes. A scenario that could not start is counted (scn_skipped) and shown in the log.
    if [ "$geometry" = grow ] && [ "${seen[scn_drained]:-0}" -lt 1 ]; then missing="$missing scn_drained=${seen[scn_drained]:-0}(<1)"; fi
    echo "${missing# }"
}

# run_volume <name> <image> <geometry grow|legacy> <operations>
run_volume() {
    local name="$1" image="$2" geometry="$3" ops="$4" clusters seed run status gaps
    python3 -B "$TREE" list "$image" "$OUT/fx/$name.initial.txt"
    clusters=$(python3 -B "$TREE" clusters "$image")
    fsck_clean "$name: fsck.fat finds the starting volume clean" "$image" "$clusters" "$OUT/fsck-$name-start.log"
    for seed in $SEEDS; do
        run="$name-seed$seed"
        status=not-run
        if [ "$(cat "$OUT/host-build.txt")" = built ]; then
            if ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 timeout 300 \
                    "$OUT/host-check" "$image" "$OUT/fx/$name.initial.txt" "$seed" "$ops" "$OUT/run-$run.final.txt" \
                    "$OUT/run-$run.img" "$geometry" > "$OUT/run-$run.log" 2>&1; then status=0; else status=$?; fi
        fi
        echo "exit=$status" > "$OUT/run-$run.status.txt"
        grep -v '^coverage:' "$OUT/run-$run.log" | tail -n 30 | sed 's/^/  /' || true
        grep -a '^coverage:' "$OUT/run-$run.log" | sed 's/^/  /' || true
        check "$run: host check ran every operation with no difference from the model" "$OUT/run-$run.status.txt" "exit=0" line
        grep -E "^fat-random: seed $seed geometry $geometry: [1-9][0-9]* operations, [1-9][0-9]* full verifications, 0 differences$" \
            "$OUT/run-$run.log" > "$OUT/run-$run.summary.txt" 2> /dev/null || true
        check "$run: it reports its operations and no difference" "$OUT/run-$run.summary.txt" "0 differences"
        if [ "$name" = 512 ]; then
            check "$run: the old create beside the foreign long name leaves two records for one name (-EIO to the extended open)" \
                "$OUT/run-$run.log" "two records answer, the extended open gives -EIO"
        fi
        gaps=$(coverage "$OUT/run-$run.log" "$geometry")
        echo "${gaps:-none}" > "$OUT/run-$run.coverage.txt"
        check "$run: every operation class reached its minimum ($gaps)" "$OUT/run-$run.coverage.txt" "none" line
        if python3 -B "$TREE" compare "$OUT/run-$run.img" "$OUT/run-$run.final.txt" > "$OUT/run-$run.mtools.log" 2>&1; then
            echo same > "$OUT/run-$run.mtools.txt"
        else
            echo different > "$OUT/run-$run.mtools.txt"
            head -n 12 "$OUT/run-$run.mtools.log" | cut -c1-300 | sed 's/^/  /'
        fi
        check "$run: mtools lists the final image as the model says" "$OUT/run-$run.mtools.txt" "same" line
        if [ -f "$OUT/run-$run.img" ]; then
            fsck_clean "$run: fsck.fat finds the final image clean" "$OUT/run-$run.img" "$clusters" "$OUT/fsck-$run.log"
        else
            echo "  FAIL $run: fsck.fat finds the final image clean (no image)"
            failures=$((failures + 1))
        fi
    done
}

echo "fat-random: 2k"
cp bin/os.bin "$OUT/fx/2k.img"
run_volume 2k "$OUT/fx/2k.img" grow 1500

echo "fat-random: 512"
mkfs.fat -F 16 -s 1 -n RORTHOX -C "$OUT/fx/512.img" 16384 > "$OUT/fx/mkfs.log" 2>&1 || { cat "$OUT/fx/mkfs.log"; exit 1; }
python3 -B "$TREE" foreign "$OUT/fx/512.img"
run_volume 512 "$OUT/fx/512.img" grow 1500

echo "fat-random: legacy"
python3 -B scripts/tests/lib/legacy-fat-image.py labelled "$OUT/fx/legacy.img" > "$OUT/fx/legacy.log"
run_volume legacy "$OUT/fx/legacy.img" legacy 700

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
if [ "$failures" -ne 0 ]; then
    echo "fat-random: $failures check(s) failed" >&2
    exit 1
fi
echo "fat-random: all checks passed"
