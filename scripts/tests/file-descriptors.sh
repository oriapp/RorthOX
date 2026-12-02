#!/usr/bin/env bash
#
# File descriptors are 1 to RORTHOX_MAX_FILE_DESCRIPTORS (slots 0 to MAX - 1), so the last one
# must work like the others: fstat, fread, fseek and fclose on it, and closing it frees its slot.
#
# Host check only (scripts/tests/host/file-descriptors.c, built with AddressSanitizer so a read
# past the end of the descriptor table stops it): the real file.c, pparser.c, fat16.c and
# streamer.c on a copy of bin/os.bin open blank.elf until the table is full, use and close the
# last descriptor, reuse slots, and try descriptors out of range. A user program can't hold
# hundreds of files open (there is no file syscall), so there is no QEMU part.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

BLANK_ELF=programs/blank/build/blank.elf
host_begin file-descriptors "$BLANK_ELF"
IMG="$OUT/file-descriptors.img"
cp bin/os.bin "$IMG"
mcopy -n -i "$IMG" ::blank.elf "$OUT/readback-blank.elf.txt"
check_that "fixture: the image has blank.elf" cmp -s "$OUT/readback-blank.elf.txt" "$BLANK_ELF"

host_check file-descriptors -fsanitize=address -Wl,--wrap=diskstreamer_seek -- \
    scripts/tests/host/file-descriptors.c scripts/tests/host/fat-host.c scripts/tests/host/kalloc.c \
    kernel/fs/pparser.c kernel/fs/file.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c kernel/disk/streamer.c \
    kernel/string/string.c kernel/memory/memory.c -- "$IMG" "$BLANK_ELF"
check "host check: every descriptor case passed" "$HOST_LOG" "file-descriptors host check: 0 of 3 cases failed" present
host_end
