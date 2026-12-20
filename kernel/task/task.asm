%include "rorthox-config.inc"
[BITS 32]

section .asm

; Export in the obj file
global restore_general_purpose_registers
global task_return
global user_registers
global task_block_switch
global task_kernel_resume
global task_call_on_own_stack

extern task_schedule

; void task_return(struct aregisters *regs)
task_return:
    mov ebp, esp
    ; PUSH THE DATA SEGMENT (SS WILL BE FINE)
    ; PUSH THE STACK ADDRESS
    ; PUSH THE FLAGS
    ; PUSH THE CODE SEGMENT
    ; PUSH THE IP

    ; Let's access the structure passed to us
    mov ebx, [ebp+4]
    ; Push the data/stack selector (absiclly push the ss)
    push dword[ebx+44]
    ; Push the stack pointer
    push dword[ebx+40]

    ; Push the task's saved flags. Keep CF PF AF ZF SF TF DF OF RF AC ID,
    ; force IF and the reserved bit 1 on, and clear IOPL, NT, VM, VIF, VIP
    ; and the other reserved bits
    mov eax, [ebx+36]
    and eax, 0x00250dd5
    or eax, 0x00000202
    push eax

    ; Push the code segment
    push dword [ebx+32]

    ; Push the IP to execute
    push dword [ebx+28]

    ; Setup some segment registers
    mov ax, [ebx+44]
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax

    push dword [ebp+4]
    call restore_general_purpose_registers
    add esp, 4

    ; Let's leave kernel land and execute in user land!
    iretd


; void restore_general_purpose_registers(struct aregisters *regs)
restore_general_purpose_registers:
    push ebp
    mov ebp, esp
    mov ebx, [ebp+8]
    mov edi, [ebx]
    mov esi, [ebx+4]
    mov ebp, [ebx+8]
    mov edx, [ebx+16]
    mov ecx, [ebx+20]
    mov eax, [ebx+24]
    mov ebx, [ebx+12]
    ; Restore base pointer
    add esp, 4 ; Restore stack pointer
    ret

; void user_registers()
; Change all the segment registers to the user data segment registers
user_registers:
    mov ax, USER_DATA_SELECTOR
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    ret

; void task_block_switch(uint32_t *save)
; The blocking half of task_block (task.c), IF=0. Pushes the registers cdecl says a callee keeps,
; stores the ESP that points at them in *save, then runs other tasks on this stack. task_schedule
; never comes back here: the task goes on when task_kernel_resume loads that ESP and returns to
; task_block for this call. EFLAGS is not saved: IF=0 and DF=0 on both sides.
task_block_switch:
    push ebp
    push ebx
    push esi
    push edi
    mov eax, [esp+20]           ; save (4 pushes + the return address above it)
    mov [eax], esp
    call task_schedule
    ud2                         ; task_schedule does not return

; void task_kernel_resume(uint32_t esp)
; esp is a value task_block_switch saved. Its stack still holds edi, esi, ebx, ebp and the return
; address into task_block, so this returns from that task_block_switch call. Whatever ran on the
; old stack is dropped. Called by task_resume with IF=0, kernel CR3 and kernel segments.
task_kernel_resume:
    mov esp, [esp+4]
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

; void task_call_on_own_stack(uint32_t stack_top, void (*function)(void))
; Loads ESP with stack_top (the top of a task's own kernel stack slot, its TSS esp0) and calls
; function there, which does not return. Both arguments are read before the stack moves; whatever
; ran on the old stack is dropped, as after task_return. EBP 0 ends a backtrace at this frame.
; Called by task_enter_user with IF=0, kernel CR3 and kernel segments.
task_call_on_own_stack:
    mov eax, [esp+8]            ; function
    mov esp, [esp+4]            ; stack_top
    xor ebp, ebp
    call eax
    ud2                         ; function does not return

;   https://wiki.osdev.org/Getting_to_Ring_3