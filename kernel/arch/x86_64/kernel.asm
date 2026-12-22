; The x86-64 kernel's first bytes, at KERNEL_LOAD_ADDRESS: the boot sector jumps here in 32-bit
; protected mode (flat 0x08/0x10 segments, IF=0), like into the i686 kernel. Long mode isn't
; entered yet, so the kernel halts here for good.
[BITS 32]

section .boot32 progbits alloc exec nowrite align=16

global _start

_start:
    cli
.halt:
    hlt
    jmp .halt
