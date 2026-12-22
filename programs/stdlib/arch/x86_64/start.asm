[BITS 64]

section .asm

global _start
extern c_start
extern rorthox_exit

; The System V ABI wants rsp 16-byte aligned at each call; a program starts at any user stack top.
_start:
    and rsp, -16
    call c_start
    mov edi, eax            ; main's status: argument 1 of syscall 9
    call rorthox_exit
    jmp $                   ; syscall 9 never returns
