#!/usr/bin/env bash
#
# fopen() must give back the path it parsed, whether the open works or not.
#
# Host check (scripts/tests/host/path-release.c): builds the real kernel/fs/file.c, pparser.c,
# fat/fat16.c and disk/streamer.c with the host C compiler and opens files from a copy of
# bin/os.bin (with a directory "dir" holding a second blank.elf added): two files that open and
# close, a missing file, a bad mode, a missing disk, a disk without a filesystem, the root alone,
# a full descriptor table and a failed descriptor allocation. Nothing may stay allocated.
# The QEMU side is in process-release.sh (a launch keeps no block, the shell's command nodes
# included) and in the heap-oom.sh cases (open-oom.sh, argument-oom.sh): a failed launch keeps no
# kernel block.
# bin/os.bin itself must not change.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

BLANK_ELF=programs/blank/build/blank.elf
host_begin path-release "$BLANK_ELF"
cp bin/os.bin "$OUT/host-disk.bin"
mmd -i "$OUT/host-disk.bin" ::dir
mcopy -i "$OUT/host-disk.bin" "$BLANK_ELF" ::dir/
host_check path-release -- \
    scripts/tests/host/path-release.c scripts/tests/host/kalloc.c kernel/fs/pparser.c kernel/fs/file.c \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
    -- "$OUT/host-disk.bin" "$BLANK_ELF"
check "host check: every fopen() case gave its path back" "$HOST_LOG" "path-release host check: 0 of"
host_end
