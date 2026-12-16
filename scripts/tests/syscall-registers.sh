#!/usr/bin/env bash
# Syscall arguments travel in registers (docs/design.md, "Syscall ABI"): the number in eax,
# arguments 1-6 in ebx, ecx, edx, esi, edi and ebp, the result in eax, and every other register
# comes back as it was. The kernel never reads the user stack for an argument.
# 1. Host check (scripts/tests/host/syscall-args.c): the real kernel/arch/i686/syscall.c takes the
#    number and the six arguments from those frame words, reads nothing past the pushad words, and
#    puts the result in eax only.
# 2. QEMU: syscheck.elf regs makes every call through raw_syscall (programs/filetest/rawcall.asm),
#    which loads each register, esp and the data selectors itself, and reports TAP results:
#    sum(2, 3) in ebx and ecx with sentinels elsewhere gives 5 and keeps ebx..ebp and esp, also with
#    esp in a freed page, esp 0xfffffff0 and null ds/es/fs/gs (they come back as the user data
#    selector); get_ticks and getkey with garbage in all six argument registers; 500 seeded sums
#    with random registers and a random esp; a bad pointer in ebx (print), ecx (rename, klog_read)
#    and edx (readdir) gives -EINVARG and changes nothing; syscall 8 with esp in a freed page writes
#    argc/argv; numbers past the table return 0; a sleep and a syscall 7 that starts blank.elf come
#    back through task_return with every register but eax kept. Both programs must end, syscheck.elf
#    with status 0, and the shell must still start a program afterwards.
#    The null ds/es/fs/gs case can only fail under KVM: TCG doesn't fault on a data access through a
#    null DS, so a kernel access before kernel_page() passes there.
# bin/os.bin must not change.
set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
host_begin syscall-registers programs/syscheck/build/syscheck.elf
host_check syscall-args $HOST_ASAN -- scripts/tests/host/syscall-args.c kernel/arch/i686/syscall.c --
[ "${HOST_ONLY:-0}" = 0 ] || { host_end; exit 0; }
IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf
syscheck_boot
syscheck_run regs regs 1 blank.elf || true
check_that "regs: status 0" test "${Q_STATUS:-}" = 0
syscheck_finish
check_image_unchanged
finish syscall-registers
