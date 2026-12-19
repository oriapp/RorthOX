#!/usr/bin/env bash
#
# The resolver of the current directory (kernel/fs/path.c): path_resolve turns a path a program
# gives (absolute "0:/a", from the root "/a", or relative "a", with "." and "..") into an absolute
# one against the current directory, and path_is_normal says whether a path is a current
# directory's form. chdir (syscall 35) uses both.
#
# Host check only (no QEMU): scripts/tests/host/path-resolve.c runs the real path.c with the
# sanitizers on a table of fixed cases (with their expected results), on fixed paths for
# path_is_normal, and on random calls from a seed, checking the rules it can check by itself (an
# error leaves an empty string, a result is absolute with no "." or ".." left, resolves to itself,
# equals the plain join without "." and "..", fits exactly in its length + 1 bytes). Then
# scripts/tests/lib/path_resolve_model.py checks every call it made against a model of its own.
#
# Env: PATH_RESOLVE_SEED=1   PATH_RESOLVE_CALLS=20000   HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

SEED="${PATH_RESOLVE_SEED:-1}"
CALLS="${PATH_RESOLVE_CALLS:-20000}"
host_begin path-resolve kernel/fs/path.c
echo "path-resolve: host check, seed $SEED, $CALLS random calls"
host_check path-resolve $HOST_UBSAN -- scripts/tests/host/path-resolve.c kernel/fs/path.c -- \
    "$OUT/records.txt" "$SEED" "$CALLS"
host_cases "host check" checks table normal random

echo "path-resolve: every call against the model"
if python3 -B scripts/tests/lib/path_resolve_model.py "$OUT/records.txt" > "$OUT/model.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$OUT/model.log" | tail -n 25
echo "exit=$status" > "$OUT/model-status.txt"
check "the model agrees with every call" "$OUT/model-status.txt" "exit=0" line
records=$(sed -n 's/^path-resolve model: \([0-9]*\) records, 0 differ$/\1/p' "$OUT/model.log")
check_that "the model read every call, $CALLS random ones at least" test "${records:-0}" -ge "$CALLS"
host_end
