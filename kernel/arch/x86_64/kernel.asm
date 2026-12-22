; The x86-64 kernel's 64-bit entry, at the start of .text in the top 2 GiB. boot32.asm jumps here in
; long mode with IF=0, the bootstrap page tables loaded and flat 0x08/0x10 segments.
%include "rorthox-config.inc"
[BITS 64]

global kernel_start64
extern kernel_main
extern stack_guard_init
extern __bss_start
extern __bss_end

section .text

kernel_start64:
    ; The boot stack through the kernel window. Its top is 16-byte aligned, as the SysV ABI wants
    ; RSP before a call.
    mov rsp, KERNEL_VIRTUAL_BASE + KERNEL_BOOT_STACK_TOP
    ; RFLAGS = 2 (bit 1 is always set): Multiboot leaves every flag but VM and IF undefined (3.2).
    ; AC=1 would let the kernel touch user pages under SMAP, DF=1 would run rep stosb backwards.
    push 2
    popfq
    xor ebp, ebp                ; the end of the frame chain
    ; Clear .bss before any C code runs: kernel.bin has no bytes for it.
    mov rdi, __bss_start
    mov rcx, __bss_end
    sub rcx, rdi
    xor eax, eax
    rep stosb
    ; No C frame may be live while the guard changes (include/kernel/stack_protector.h).
    call stack_guard_init
    call kernel_main
.halt:
    cli
    hlt
    jmp .halt
