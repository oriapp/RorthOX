#!/usr/bin/env bash
#
# An ELF file bigger than ELF_FILE_LIMIT_BYTES (config.mk) is refused with -ENOMEM before the
# kernel allocates its buffer or reads more than the ELF magic, and it is never run as a flat binary.
#
# 1. Host check (scripts/tests/host/elf-limit.c): the real ELF loader and process loader on the
#    host with a ledger of every allocation request and read: a file of exactly the limit loads,
#    the limit + 1, + 4096, 2 GiB and 4 GiB - 1 are refused right after the magic with nothing
#    allocated or read after it and no request above 64 KiB before it, the output pointer kept,
#    the file closed, the heap and task list as before and the file opened once. A file of the
#    limit + 1 without the ELF magic still goes to the flat binary loader, which refuses it by the
#    load window.
# 2. QEMU: a copy of the image gets syscheck.elf and big.elf (blank.elf padded with zeroes to the
#    limit + 1 bytes). syscheck starts big.elf with syscall 7 and must get -3 (-ENOMEM); nothing
#    may start (big.elf has no "# end" line), and blank.elf still runs afterwards.
# bin/os.bin itself must not change.
#
# Env: HOST_CC=cc   HOST_ONLY=1 (host check only)

set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
BLANK_ELF=programs/blank/build/blank.elf
host_begin elf-limit "$BLANK_ELF"

echo "elf-limit: host check"
host_check elf-limit -rdynamic -Wl,--wrap=kzalloc -Wl,--wrap=kmalloc -Wl,--wrap=fread -- \
    scripts/tests/host/elf-limit.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -- "$BLANK_ELF"
for c in elf_load-at-limit elf_load-limit+1 elf_load-limit+page elf_load-2GiB elf_load-4GiB-1 \
        process_load-at-limit process_load-limit+1 process_load-4GiB-1 raw-limit+1; do
    check "host $c" "$HOST_LOG" "PASS $c" line
done
check "host: every case ran and passed" "$HOST_LOG" "elf-limit host check: 0 of 9 cases failed" line
if [ "${HOST_ONLY:-0}" != 0 ]; then host_end; exit 0; fi

IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf
# blank.elf with zeroes after it: still a good ELF file, one byte over the limit.
cp "$BLANK_ELF" "$OUT/big.elf"
truncate -s "$((ELF_FILE_LIMIT_BYTES + 1))" "$OUT/big.elf"
mcopy -o -i "$IMAGE" "$OUT/big.elf" ::big.elf
rm -f "$OUT/big.elf"
# Nothing starts: big.elf has no "# end" line (counted at the end, after the blank.elf run gave a wrongly
# started child time to end), and syscheck.elf ended once.
syscheck_boot
syscheck_run big.elf 'big.elf -3' || true
check_that "big.elf: status 0" test "${Q_STATUS:-}" = 0
syscheck_finish
check_that "big.elf did not start" test "$(log_count "$(syscheck_end_ere big.elf)")" = 0
check_image_unchanged
finish elf-limit
