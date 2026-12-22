; The x86-64 interrupt and exception entry: one stub per vector (idt.c points each gate at it),
; all ending in interrupt_common, which builds struct interrupt_frame (<asm/frame.h>) and calls
; interrupt_handler(vector, frame, cr2).
%include "rorthox-config.inc"
%if TOTAL_INTERRUPTS != 256
%fatal "TOTAL_INTERRUPTS must be 256: x86 has 256 interrupt vectors"
%endif
[BITS 64]

extern interrupt_handler
global interrupt_pointer_table

section .asm progbits alloc exec nowrite align=16

; Vectors where the CPU pushes an error code after RIP (Intel SDM Vol. 3A, Table 6-1: #DF 8,
; #TS 10, #NP 11, #SS 12, #GP 13, #PF 14, #AC 17, #CP 21; AMD APM Vol. 2: #VC 29, #SX 30). For the
; others the stub pushes 0 in its place, so every frame has the same layout.
%define error_code_vector(n) ((n) == 8 || ((n) >= 10 && (n) <= 14) || (n) == 17 || (n) == 21 || (n) == 29 || (n) == 30)

%macro interrupt 1
int%1:
%if !error_code_vector(%1)
    push qword 0
%endif
    push qword %1
    jmp interrupt_common
%endmacro

%assign i 0
%rep TOTAL_INTERRUPTS
    interrupt i
%assign i i+1
%endrep

; In long mode the CPU aligns RSP down to 16 bytes, then always pushes SS, RSP, RFLAGS, CS and RIP,
; from ring 0 too (Intel SDM Vol. 3A 6.14.2); IF is clear (interrupt gates). With the error code,
; the vector and 15 registers that is 22 words, 176 bytes, so RSP is 16-byte aligned again at the
; call, as the SysV ABI wants.
;
; NMI runs on IST2 and isn't re-entrant: an iretq inside it (a nested exception's) would let the
; next NMI in on the same IST stack, over the first one's frame. That is fine while the NMI path
; only returns or panics, as it does now.
interrupt_common:
    push rax
    push rcx
    push rdx
    push rbx
    push rbp
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    ; RFLAGS = 2 (only the always-1 bit). Delivery clears TF, NT, RF and IF but leaves AC and DF as
    ; the interrupted code had them (SDM Vol. 3A 6.12.1.3): AC=1 would let the kernel touch user
    ; pages with SMAP on, and C code expects DF=0. popfq needs no SMAP (clac would be #UD without
    ; it) and clears both; IF stays clear. iretq restores the interrupted RFLAGS from the frame.
    push qword 2
    popfq
    mov edi, [rsp + 15 * 8]     ; the vector
    mov rsi, rsp                ; the frame
    mov rdx, cr2                ; read before any C code: a page fault there would change it
    call interrupt_handler
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    pop rdx
    pop rcx
    pop rax
    add rsp, 16                 ; the vector and the error code
    iretq

; 8-aligned: idt.c reads it as uintptr_t[] (NASM's ELF default for .rodata is align=4).
section .rodata progbits alloc noexec nowrite align=8

interrupt_pointer_table:
%assign i 0
%rep TOTAL_INTERRUPTS
    dq int%[i]
%assign i i+1
%endrep
