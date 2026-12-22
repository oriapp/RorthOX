CROSS_COMPILE ?= x86_64-elf-
# The kernel runs in the top 2 GiB (-mcmodel=kernel), uses no SSE (-mgeneral-regs-only) and no
# red zone: an interrupt pushes its frame right below RSP, over anything kept there. No unwind
# tables: nothing reads .eh_frame, and the linker script has no place for it.
ARCH_CFLAGS := -m64 -mcmodel=kernel -mno-red-zone -mgeneral-regs-only -fno-pic -fno-asynchronous-unwind-tables
# The canary lives in one global word, __stack_chk_guard, not at %fs:0x28.
ARCH_STACKPROTECTOR_CFLAGS := -mstack-protector-guard=global
ARCH_AFLAGS := -f elf64
# User programs: ELF64 objects, linked with ld's x86-64 emulation.
PROG_ARCH_AFLAGS := -f elf64
PROG_LDEMULATION := elf_x86_64
QEMU_SYSTEM := qemu-system-x86_64
QEMU_CPU_DEFAULT := max
