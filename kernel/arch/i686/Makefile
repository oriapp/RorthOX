CROSS_COMPILE ?= i686-elf-
ARCH_CFLAGS := -mgeneral-regs-only
# The canary lives in one global word, __stack_chk_guard (stack_protector.c). Pinned, so a
# compiler whose default is the TLS guard (%gs:0x14) can't read a constant from low memory.
ARCH_STACKPROTECTOR_CFLAGS := -mstack-protector-guard=global
ARCH_AFLAGS := -f elf
# User programs: ELF32 objects, linked with ld's i386 emulation.
PROG_ARCH_AFLAGS := -f elf
PROG_LDEMULATION := elf_i386
QEMU_SYSTEM := qemu-system-i386
QEMU_CPU_DEFAULT := qemu32
