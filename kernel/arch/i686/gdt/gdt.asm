section .asm
global gdt_load

gdt_load:
    mov eax, [esp+4]
    mov [gdt_descriptor + 2], eax
    mov ax, [esp+8]
    mov [gdt_descriptor], ax
    lgdt [gdt_descriptor]
    ; No LDT: LDTR still holds its reset cache (base 0, limit 0xffff), which would let a TI=1
    ; selector read descriptors from linear 0..0xffff. A null selector leaves every later LDT
    ; reference #GP (Intel SDM Vol. 2A LLDT).
    xor eax, eax
    lldt ax
    ret

section .data
gdt_descriptor:
    dw 0x00 ; Limit (size - 1)
    dd 0x00 ; GDT Start Address
