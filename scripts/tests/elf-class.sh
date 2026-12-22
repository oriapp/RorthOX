#!/usr/bin/env bash
#
# The loader runs ELF programs of the build's own class and machine only: the other class or
# machine is -EINFORMAT before the file buffer exists and never runs as a flat binary, and a
# 64-bit address is not cut to 32 bits. Host check (scripts/tests/host/elf-class.c), built with
# the i686 class rule and with the x86-64 one, so each class is accepted on its own side and
# refused on the other. The process stand-ins are i686's, whichever architecture the job builds.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin elf-class

for rule in i686 x86_64; do
    flag=
    [ "$rule" = x86_64 ] && flag="-D_GNU_SOURCE -include kernel/arch/x86_64/include/asm/elf.h"
    RORTHOX_ARCH=i686 host_check "elf-class-$rule" $flag -rdynamic -- \
        scripts/tests/host/elf-class.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
        kernel/task/task.c kernel/loader/formats/elfloader.c kernel/string/string.c kernel/memory/memory.c
    check "$rule class rule: every case passed" "$HOST_LOG" "elf-class host check: 0 of"
done
host_end
