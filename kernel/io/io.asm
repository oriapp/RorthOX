section .asm

global insb
global insw
global outb
global outw
global insw_string
global outsw_string

insb:       ; input byte string from port
    push ebp
    mov ebp, esp

    xor eax, eax
    mov edx, [ebp+8]
    in al, dx

    pop ebp
    ret

insw:       ; input word string from port
    push ebp
    mov ebp, esp

    xor eax, eax
    mov edx, [ebp+8]
    in ax, dx

    pop ebp
    ret

outb:
    push ebp
    mov ebp, esp

    mov eax, [ebp+12]
    mov edx, [ebp+8]
    out dx, al

    pop ebp
    ret

outw:
    push ebp
    mov ebp, esp

    mov eax, [ebp+12]
    mov edx, [ebp+8]
    out dx, ax

    pop ebp
    ret
; read edx=port, edi=buffer, ecx=words (cdecl); stores through ES:EDI
insw_string:
    push ebp
    mov ebp, esp
    push edi
    mov edx, [ebp+8]
    mov edi, [ebp+12]
    mov ecx, [ebp+16]
    cld
    rep insw
    pop edi
    pop ebp
    ret

; write edx=port, esi=buffer, ecx=words (cdecl); loads through DS:ESI
outsw_string:
    push ebp
    mov ebp, esp
    push esi
    mov edx, [ebp+8]
    mov esi, [ebp+12]
    mov ecx, [ebp+16]
    cld
    rep outsw
    pop esi
    pop ebp
    ret
