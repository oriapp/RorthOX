#!/usr/bin/env bash
#
# A failed ELF load must give back the ELF object and the file buffer and close the file, and a
# file that is not an ELF file must be gone from the heap before the kernel tries it as a flat
# binary.
#
# 1. Host check (scripts/tests/host/elf-load.c): builds kernel/loader/formats/elfloader.c and the
#    whole of kernel/task/process.c with the host C compiler, against the file and paging
#    stand-ins of scripts/tests/host/process-host.c, and makes the object allocation, fopen, fstat,
#    the buffer allocation, fread and the format check fail in turn, and fread come back short
#    (must be -EIO, no flat binary). A failed fopen must come back with its own error (-ENOENT,
#    -ENOTDIR, -EINVARG, -ENOMEM, -EIO) and a failed fstat with its own (a directory: -EISDIR),
#    also through process_load_data.
# 2. QEMU: the "elfdata" case of programs/oomtest, run through heap-oom.sh: allocating the
#    buffer for blank.elf fails, and the ELF object must not stay taken (oomtest.c has the
#    expected count). blank.elf must start from the shell afterwards.
# bin/os.bin itself must not change.
#
# Env: HOST_CC=cc   and the heap-oom.sh variables (BOOT_TIMEOUT, RUN_TIMEOUT)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
BLANK_ELF=programs/blank/build/blank.elf

echo "elf-unwind: host check of elf_load()"
host_begin elf-unwind "$BLANK_ELF"
host_check elf-unwind -rdynamic -- \
    scripts/tests/host/elf-load.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/task/task.c kernel/loader/formats/elfloader.c kernel/string/string.c kernel/memory/memory.c \
    -- "$BLANK_ELF"
check "host check: every elf_load case passed" "$HOST_LOG" "elf-load host check: 0 of"
# The host results are complete here; heap-oom.sh writes its own list below.
echo "1..$Q_CHECKS"

if OOM_SUITE=elf-unwind OOM_CASES=elfdata bash scripts/tests/heap-oom.sh; then
    qemu_rc=0
else
    qemu_rc=$?
fi

if [ "$failures" -ne 0 ]; then
    echo "# elf-unwind: the host check failed" >&2
    exit 1
fi
exit "$qemu_rc"
