#!/usr/bin/env bash
# Raw programs must fit the load window before any file-sized allocation.
set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/raw-program
mkdir -p "$OUT"
rm -f "$OUT/host-check" "$OUT/host-build.log" "$OUT/host-check.log"
host_failed=0
if "${HOST_CC:-cc}" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -rdynamic -w \
    -I kernel -I build/config -I scripts/tests/host \
    scripts/tests/host/raw-program.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -Wl,--wrap=kzalloc \
    -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    "$OUT/host-check" programs/blank/build/blank.elf > "$OUT/host-check.log" 2>&1 || host_failed=1
    cat "$OUT/host-check.log"
else
    cat "$OUT/host-build.log"
    host_failed=1
fi
[ "${HOST_ONLY:-0}" = 0 ] || exit "$host_failed"
base_sum=$(sha256sum bin/os.bin)
IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf
# Tiny executable raw file: print its marker, then syscall exit; pad to exact window. It writes its own
# result line to the debug log (syscall 26), which proves it ran.
cat > "$OUT/raw.asm" <<'ASM'
BITS 32
%include "rorthox-config.inc"
ORG PROGRAM_LOAD_ADDRESS
push ok_line
mov eax, SYSCALL_DEBUG_WRITE
int SYSCALL_VECTOR
add esp, 4
push plan_line
mov eax, SYSCALL_DEBUG_WRITE
int SYSCALL_VECTOR
add esp, 4
mov eax, SYSCALL_EXIT
int SYSCALL_VECTOR
jmp $
ok_line: db 'ok 1 the raw program ran', 0
plan_line: db '1..1', 0
ASM
# Read the common load window, not a second independently configured limit.
window=$(awk '/^#define RORTHOX_PROGRAM_VIRTUAL_ADDRESS /{a=$3} /^#define RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT /{b=$3} END{print a,b}' build/config/rorthox-config.h)
read -r low high <<< "$window"
nasm -DPROGRAM_LOAD_ADDRESS="$low" -I build/config/ -f bin "$OUT/raw.asm" -o "$OUT/full.bin"
truncate -s "$((high-low))" "$OUT/full.bin"
: > "$OUT/empty.bin"
cp "$OUT/full.bin" "$OUT/big.bin"
truncate -s "$((high-low+1))" "$OUT/big.bin"
for f in empty big full; do mcopy -o -i "$IMAGE" "$OUT/$f.bin" "::$f.bin"; done
syscheck_boot
# empty and big raw files are refused with -EINVARG (-2) and never run; the full window runs.
for f in ${RAW_CASES:-empty big full}; do
    if [ "$f" = full ]; then
        syscheck_run "$f.bin" "$f.bin" 1 "$f.bin" || true
    else
        syscheck_run "$f.bin" "$f.bin -2" || true
    fi
    check_that "$f.bin: status 0" test "${Q_STATUS:-}" = 0
done
syscheck_finish
# Counted at the end, after the blank.elf run gave a wrongly started program time to end.
for f in ${RAW_CASES:-empty big full}; do
    if [ "$f" = full ]; then want=1; else want=0; fi
    check_that "$f.bin ran $want time(s)" test "$(log_count "$(syscheck_end_ere "$f.bin")")" = "$want"
done
[ "$base_sum" = "$(sha256sum bin/os.bin)" ] || { echo 'FAIL shipped image changed'; failures=$((failures+1)); }
failures=$((failures+host_failed))
finish raw-program
