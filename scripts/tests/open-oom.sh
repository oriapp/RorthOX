#!/usr/bin/env bash
#
# Opening a file must never write through a failed allocation, never return part of a path,
# and must give back what it allocated when it fails.
#
# 1. Host check (scripts/tests/host/open-path.c): builds the real path parser, VFS, FAT16 and
#    disk streamer code with the host C compiler, reads a copy of bin/os.bin (with a directory
#    "dir" holding a second blank.elf added), and makes each allocation, then each disk read, of
#    path parsing, FAT16 setup and fopen fail in turn. See that file for the cases. Allocations
#    inside fat16_load_fat_directory() are not skipped: at least two of them (the directory and
#    its entries) must fail and unwind cleanly.
# 2. QEMU: the "open..." cases of programs/oomtest, run through heap-oom.sh: oomtest.elf leaves
#    5 to 11 free heap blocks, so one allocation of opening blank.elf fails (the path root, the
#    first name, the first path part, the FAT descriptor, the FAT item, the copy of the directory
#    entry, the file descriptor). The syscall must return -ENOMEM (-EIO for the FAT item and the
#    directory-entry copy), keep only the expected blocks,
#    and blank.elf must start from the shell afterwards.
# bin/os.bin itself must not change.
#
# Env: HOST_CC=cc   OPEN_OOM_CASES="openroot ..." (run only these QEMU cases)
#      and the heap-oom.sh variables (BOOT_TIMEOUT, RUN_TIMEOUT)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
BLANK_ELF=programs/blank/build/blank.elf

echo "open-oom: host check of the file open path"
host_begin open-oom "$BLANK_ELF"
cp bin/os.bin "$OUT/host-disk.bin"
mmd -i "$OUT/host-disk.bin" ::dir
mcopy -i "$OUT/host-disk.bin" "$BLANK_ELF" ::dir/
host_check open-oom -rdynamic -- \
    scripts/tests/host/open-path.c scripts/tests/host/kalloc.c kernel/fs/pparser.c kernel/fs/file.c \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
    -- "$OUT/host-disk.bin" "$BLANK_ELF"
check "host check: every open path case passed" "$HOST_LOG" "open-path host check: 0 of"
check_that "host check: allocations inside fat16_load_fat_directory failed and unwound" \
    grep -qE "open-path host check: .* \(([2-9]|[1-9][0-9]+) allocation failures inside fat16_load_fat_directory\)" "$HOST_LOG"
# The host results are complete here; heap-oom.sh writes its own list below.
echo "1..$Q_CHECKS"

if OOM_SUITE=open-oom \
    OOM_CASES="${OPEN_OOM_CASES:-openroot openpart opennode openfat openitem openclone openvfs}" \
    bash scripts/tests/heap-oom.sh; then
    qemu_rc=0
else
    qemu_rc=$?
fi

if [ "$failures" -ne 0 ]; then
    echo "# open-oom: the host check failed" >&2
    exit 1
fi
exit "$qemu_rc"
