#!/usr/bin/env bash
#
# strtok(str, ...) must start over when it gets a new string, even when the last string isn't
# finished (K25: the user library's strtok kept going through the old string).
#
# Host check (scripts/tests/host/strtok.c): the real programs/stdlib/src/string.c built with
# the host C compiler, every symbol prefixed with "user_" so it cannot clash with the host C
# library. Fixed steps (a new string after an unfinished one, after a one-token string, after
# an empty string, leading/repeated/trailing delimiters, calls after the end) and many random
# calls compared with a model of strtok: token start and the bytes of every string.
# strtok is plain C that never calls the kernel, so it needs no QEMU.
#
# Env: HOST_CC=cc   OBJCOPY=objcopy

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
OBJCOPY="${OBJCOPY:-objcopy}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/strtok
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.o "$OUT"/*.txt

echo "strtok: host check of the user library's strtok"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I build/config \
        -c programs/stdlib/src/string.c -o "$OUT/user-string.o" > "$OUT/host-build.log" 2>&1 &&
    "$OBJCOPY" --prefix-symbols=user_ "$OUT/user-string.o" "$OUT/user-string-prefixed.o" >> "$OUT/host-build.log" 2>&1 &&
    "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -w -I scripts/tests/host \
        scripts/tests/host/strtok.c "$OUT/user-string-prefixed.o" \
        -o "$OUT/host-check" >> "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log" | head -n 30
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"  "$OUT/host-status.txt" "exit=0" line
check_that "host check: the fixed steps ran"       grep -qE '^fixed steps: [1-9][0-9]* checks$' "$OUT/host-check.log"
check_that "host check: the random calls ran"      grep -qE '^random calls: [1-9][0-9]* calls, [1-9][0-9]* checks$' "$OUT/host-check.log"
check_that "host check: no check failed"           grep -qE '^strtok host check: 0 of [1-9][0-9]* checks failed$' "$OUT/host-check.log"
if [ "$failures" -ne 0 ]; then
    echo "strtok: $failures check(s) failed" >&2
    exit 1
fi
echo "strtok: all checks passed"
