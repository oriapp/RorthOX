[BITS 32]

section .asm

global _start
extern c_start
extern rorthox_exit

global _start

_start:
    call c_start
    push eax                ; main's status: argument 1 of syscall 9
    call rorthox_exit
    jmp $                   ; syscall 9 never returns

;   Debug
;   ndisasm -b32 ./blank.bin