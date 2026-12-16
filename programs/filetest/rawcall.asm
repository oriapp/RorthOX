BITS 32
%include "rorthox-config.inc"

; struct raw_call (rawcall.h asserts the same offsets)
RAW_EAX equ 0
RAW_EBX equ 4
RAW_ECX equ 8
RAW_EDX equ 12
RAW_ESI equ 16
RAW_EDI equ 20
RAW_EBP equ 24
RAW_ESP equ 28
RAW_FLAGS equ 32
RAW_DS equ 36
RAW_ES equ 40
RAW_FS equ 44
RAW_GS equ 48
RAW_CALL_ESP equ 1
RAW_CALL_NULL_SEGMENTS equ 2

; Writable scratch: the .asm section is mapped read-only.
section .bss
call_pointer: resd 1
real_esp: resd 1
result: resd 1
esp_after: resd 1

section .asm
global raw_syscall:function

; int raw_syscall(struct raw_call *call)
; One int SYSCALL_VECTOR with eax, ebx, ecx, edx, esi, edi, ebp (and esp with RAW_CALL_ESP)
; loaded from *call, every register stored back into *call afterwards, eax returned. From the
; loads to the restore nothing may use the stack (esp may be anything) or ds (it may be null):
; the struct pointer and the real esp wait in .bss and are reached through ss, which stays the
; user data selector. A bad esp at the int is harmless: the CPU switches to the TSS stack and
; only pushes the old ss:esp as data (Intel SDM Vol. 3A 6.12.1).
raw_syscall:
    push ebp                    ; cdecl: the caller's ebp, ebx, esi and edi come back
    push ebx
    push esi
    push edi
    mov eax, [esp + 20]
    mov [call_pointer], eax
    mov [real_esp], esp
    test dword [eax + RAW_FLAGS], RAW_CALL_NULL_SEGMENTS
    jz .registers
    mov ecx, 0
    ; An IRQ from here to the int returns through task_page() or task_return, which load the
    ; user data selector again, so that call enters with the user data selector in ds/es/fs/gs.
    mov ds, ecx
    mov es, ecx
    mov fs, ecx
    mov gs, ecx
.registers:
    mov ebx, [ss:eax + RAW_EBX]
    mov ecx, [ss:eax + RAW_ECX]
    mov edx, [ss:eax + RAW_EDX]
    mov esi, [ss:eax + RAW_ESI]
    mov edi, [ss:eax + RAW_EDI]
    mov ebp, [ss:eax + RAW_EBP]
    test dword [ss:eax + RAW_FLAGS], RAW_CALL_ESP
    jz .number
    mov esp, [ss:eax + RAW_ESP]
.number:
    mov eax, [ss:eax + RAW_EAX] ; last: eax was the struct pointer
    int SYSCALL_VECTOR
    mov [ss:result], eax
    mov [ss:esp_after], esp
    mov esp, [ss:real_esp]
    mov eax, [ss:call_pointer]
    mov [ss:eax + RAW_EBX], ebx
    mov [ss:eax + RAW_ECX], ecx
    mov [ss:eax + RAW_EDX], edx
    mov [ss:eax + RAW_ESI], esi
    mov [ss:eax + RAW_EDI], edi
    mov [ss:eax + RAW_EBP], ebp
    mov ecx, [ss:esp_after]
    mov [ss:eax + RAW_ESP], ecx
    mov ecx, [ss:result]
    mov [ss:eax + RAW_EAX], ecx
    xor ecx, ecx
    mov cx, ds
    mov [ss:eax + RAW_DS], ecx
    mov cx, es
    mov [ss:eax + RAW_ES], ecx
    mov cx, fs
    mov [ss:eax + RAW_FS], ecx
    mov cx, gs
    mov [ss:eax + RAW_GS], ecx
    mov cx, ss                  ; the C code needs its data selectors back
    mov ds, ecx
    mov es, ecx
    mov fs, ecx
    mov gs, ecx
    mov eax, [result]
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret
