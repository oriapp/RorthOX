#!/usr/bin/env bash
#
# The line `ls` prints for a directory entry and the colour it gets (programs/ls/format.c): the name,
# a '/' after a directory, a newline; "." and ".." hidden; light blue for a directory, light green
# for a name ending in .elf (any case), light grey for a read-only file, no colour for the rest; a
# line that doesn't fit the buffer is -ERANGE and writes nothing; a NULL argument or an empty name
# is -EINVARG.
#
# Host check only (no QEMU): scripts/tests/host/ls-format.c builds the real format.c on its own
# (no library code) with the sanitizers on and calls it with buffers and names that end at an
# unmapped page, against a model written in the check. The QEMU side (what ls shows on the screen,
# by bare name through PATH) is coreutils.sh.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin ls-format programs/ls/format.c
echo "ls-format: host check"
host_check ls-format $HOST_UBSAN -I programs/ls -- scripts/tests/host/ls-format.c programs/ls/format.c --
host_cases "host check" checks table sweep hidden bounds invalid
host_end
