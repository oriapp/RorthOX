#!/usr/bin/env bash
#
# The text of the `edit` program and what its keys do to it (programs/edit/edit_buffer.c): insert, split,
# join and delete at the edges of a line and of the text, the cursor keys and the goal column of Up and
# Down, the 32 KiB limit (a load or an insert one byte over it is refused whole), CR bytes dropped on
# load, the bytes a save writes (lines joined with '\n', a '\n' after a last line that isn't empty), and
# the view (the cursor always in it, the cells it shows) and the rows a redraw prints (edit_view.c).
#
# Host check only (no QEMU): scripts/tests/host/edit-buffer.c builds the real edit_buffer.c on its own
# (no library code) with the sanitizers on and drives it with fixed cases and seeded random keys
# against a model of lines written in the check. The QEMU side (typing, saving and quitting on a disk
# image) is edit.sh.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin edit-buffer programs/edit/edit_buffer.c programs/edit/edit_view.c
echo "edit-buffer: host check"
host_check edit-buffer $HOST_UBSAN -I programs/edit -- scripts/tests/host/edit-buffer.c programs/edit/edit_buffer.c programs/edit/edit_view.c --
host_cases "host check" checks edges limit crlf roundtrip model view rows
host_end
