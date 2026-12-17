#!/usr/bin/env bash
# Check only C lines changed since the selected base revision.
set -euo pipefail

if [ "$#" -ne 1 ] || [ -z "$1" ]; then
    echo "usage: $0 <base-revision>" >&2
    exit 2
fi
if ! command -v clang-format-18 >/dev/null 2>&1 ||
   ! git clang-format-18 -h >/dev/null 2>&1; then
    echo 'clang-format-18 and git clang-format-18 are required' >&2
    exit 77
fi
if ! git rev-parse --verify -q "$1^{commit}" >/dev/null; then
    echo "unknown base revision: $1" >&2
    exit 2
fi
if ! git merge-base --is-ancestor "$1" HEAD; then
    echo "base revision is not an ancestor of HEAD: $1" >&2
    exit 2
fi

result=$(mktemp)
trap 'rm -f "$result"' EXIT
# Two revisions keep uncommitted local work out of the comparison.
rc=0
if git clang-format-18 --binary clang-format-18 --diff --extensions c,h "$1" HEAD > "$result" 2>&1; then
    rc=0
else
    rc=$?
fi
if [ "$rc" -eq 1 ] && grep -q '^diff --git ' "$result"; then
    cat "$result"
    exit 1
fi
if [ "$rc" -ne 0 ]; then
    cat "$result" >&2
    exit "$rc"
fi
exit 0
