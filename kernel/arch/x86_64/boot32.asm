; The x86-64 kernel's first bytes, at KERNEL_LOAD_ADDRESS. Linked at its physical address (.boot32),
; as it runs with paging off. Both boot paths arrive in 32-bit protected mode with IF=0: the boot
; sector at _start (its flat 0x08/0x10 segments), a Multiboot 1 loader (GRUB, QEMU -kernel) at
; multiboot_entry. This code checks that the CPU has long mode, builds the bootstrap page tables,
; enters long mode (Intel SDM Vol. 3A 10.8.5) and jumps to kernel_start64 (kernel.asm) in the top 2 GiB.
%include "rorthox-config.inc"
[BITS 32]

global _start
global multiboot_header
global multiboot_entry
extern kernel_start64
extern multiboot_info_addr_phys ; linker.ld: the physical address of multiboot_info_addr (boot/args.c)
extern __boot32_bss_end         ; linker.ld: the end of everything loaded or zeroed at boot

; The direct map's base, ARCH_DIRECT_MAP_OFFSET in asm/page.h.
DIRECT_MAP_OFFSET equ 0xffff800000000000
; Table indexes of an address: PML4 bits 47:39, PDPT bits 38:30 (Intel SDM Vol. 3A 4.5).
%define PML4_INDEX(a) (((a) >> 39) & 511)
%define PDPT_INDEX(a) (((a) >> 30) & 511)
PAGE_PRESENT equ 1 << 0
PAGE_WRITE   equ 1 << 1
PAGE_LARGE   equ 1 << 7         ; PS in a page-directory entry: a 2 MiB page
PAGE_SIZE    equ 0x1000
LARGE_PAGE_SIZE equ 0x200000
; The page under the boot stack, left out of the map: a kernel stack overflow faults there (and
; the #DF runs on its own stack, IST1) instead of writing over what lies below.
BOOT_STACK_GUARD equ KERNEL_BOOT_STACK_TOP - KERNEL_BOOT_STACK_SIZE - PAGE_SIZE
%if KERNEL_BOOT_STACK_TOP > LARGE_PAGE_SIZE
%fatal "the boot stack must lie in the first 2 MiB, which boot_pt maps in 4 KiB pages"
%endif
CR0_WP  equ 1 << 16
CR0_PG  equ 1 << 31
CR4_PAE equ 1 << 5
IA32_EFER equ 0xc0000080
EFER_LME  equ 1 << 8
EFER_NXE  equ 1 << 11
CPUID_80000001_EDX_NX equ 1 << 20
CPUID_80000001_EDX_LM equ 1 << 29
EFLAGS_ID equ 1 << 21
VGA_TEXT  equ 0xb8000
DEBUGCON_PORT equ 0xe9

section .boot32 progbits alloc exec nowrite align=16

_start:
    cli
    mov ax, KERNEL_DATA_SELECTOR
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, KERNEL_BOOT_STACK_TOP
    ; A20 on through port 0x92 (System Control Port A), only if it is off: bit 1 is A20, bit 0 a
    ; fast reset, written as 0. The boot sector has turned it on already, so this never writes.
    in al, 0x92
    test al, 2
    jnz boot32_common
    or al, 2
    and al, 0xfe
    out 0x92, al
    jmp boot32_common

; Multiboot 1 (spec 0.6.96, 3.1): the address fields (flags bit 16) say where to load the flat
; kernel.bin, zero up to bss_end_addr and enter, all as physical addresses, so a loader never reads
; the ELF64 file. Flags bit 1 asks for the memory map. The boot sector never runs the code below.
MULTIBOOT_HEADER_MAGIC equ 0x1BADB002
MULTIBOOT_HEADER_FLAGS equ 0x00010002  ; memory information, address fields
MULTIBOOT_BOOT_MAGIC   equ 0x2BADB002  ; in EAX at entry

align 4, db 0
multiboot_header:
    dd MULTIBOOT_HEADER_MAGIC
    dd MULTIBOOT_HEADER_FLAGS
    dd -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_HEADER_FLAGS) ; checksum
    dd multiboot_header     ; header_addr
    dd KERNEL_LOAD_ADDRESS  ; load_addr: file offset 0 is _start
    dd 0                    ; load_end_addr: the whole file
    dd __boot32_bss_end     ; bss_end_addr: .bss and the bootstrap page tables
    dd multiboot_entry      ; entry_addr

; The loader enters with paging off, IF=0, A20 on and flat 32-bit CS, DS, ES, FS, GS and SS of its
; own GDT, but no stack (spec 3.2). EBX holds the physical address of the Multiboot information: kept
; in multiboot_info_addr, in .data, which nothing clears.
multiboot_entry:
    cli
    cmp eax, MULTIBOOT_BOOT_MAGIC
    jne .bad_magic
    mov [multiboot_info_addr_phys], ebx
    mov esp, KERNEL_BOOT_STACK_TOP
    jmp boot32_common
.bad_magic:                     ; not started by a Multiboot loader
    cli
    hlt
    jmp .bad_magic

; Flat 32-bit segments, ESP = the boot stack (physical), IF=0, paging off.
boot32_common:
    cld
    ; CPUID exists when EFLAGS.ID can be changed (Intel SDM Vol. 1 3.4.3.3); without it, there is
    ; no long mode either.
    pushfd
    pop eax
    mov ecx, eax
    xor eax, EFLAGS_ID
    push eax
    popfd
    pushfd
    pop eax
    push ecx
    popfd
    xor eax, ecx
    test eax, EFLAGS_ID
    jz no_long_mode
    ; Long mode is CPUID 80000001h EDX bit 29, once the extended leaves go that far (Vol. 2A CPUID).
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, CPUID_80000001_EDX_LM
    jz no_long_mode
    mov esi, edx                ; for the NX bit below

    ; The bootstrap page tables. No loader has to zero them (the boot sector loads only the file),
    ; so they are cleared here first. One page directory maps the first 1 GiB three times: at 0
    ; (this code runs there while paging comes on), at the direct map and at the kernel window.
    ; Identity and direct map share one PDPT (both use its entry 0). Its first 2 MiB are 4 KiB
    ; pages (boot_pt), all present but the boot stack's guard page; the rest are 2 MiB pages.
    mov edi, boot_pml4
    mov ecx, (boot_tables_end - boot_pml4) / 4
    xor eax, eax
    rep stosd
    mov dword [boot_pml4 + PML4_INDEX(0) * 8], boot_pdpt_low + PAGE_PRESENT + PAGE_WRITE
    mov dword [boot_pml4 + PML4_INDEX(DIRECT_MAP_OFFSET) * 8], boot_pdpt_low + PAGE_PRESENT + PAGE_WRITE
    mov dword [boot_pml4 + PML4_INDEX(KERNEL_VIRTUAL_BASE) * 8], boot_pdpt_high + PAGE_PRESENT + PAGE_WRITE
    mov dword [boot_pdpt_low + PDPT_INDEX(0) * 8], boot_pd + PAGE_PRESENT + PAGE_WRITE
    mov dword [boot_pdpt_high + PDPT_INDEX(KERNEL_VIRTUAL_BASE) * 8], boot_pd + PAGE_PRESENT + PAGE_WRITE
    mov edi, boot_pd
    mov eax, PAGE_PRESENT + PAGE_WRITE + PAGE_LARGE
    mov ecx, 512
.fill_pd:
    mov [edi], eax              ; the high half of each entry stays 0
    add eax, LARGE_PAGE_SIZE
    add edi, 8
    dec ecx
    jnz .fill_pd
    mov edi, boot_pt
    mov eax, PAGE_PRESENT + PAGE_WRITE
    mov ecx, LARGE_PAGE_SIZE / PAGE_SIZE
.fill_pt:
    mov [edi], eax
    add eax, PAGE_SIZE
    add edi, 8
    dec ecx
    jnz .fill_pt
    mov dword [boot_pt + BOOT_STACK_GUARD / PAGE_SIZE * 8], 0
    mov dword [boot_pd], boot_pt + PAGE_PRESENT + PAGE_WRITE

    ; Our GDT first, while protected mode still runs on the old CS: its data segment works in both
    ; modes, its code segment only once long mode is active.
    lgdt [boot_gdt_descriptor]
    mov ax, KERNEL_DATA_SELECTOR
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; IA-32e mode in the order of Intel SDM Vol. 3A 10.8.5: PAE, CR3 = the PML4, EFER.LME, then
    ; CR0.PG, which sets EFER.LMA. NXE only when the CPU has NX: setting it otherwise is a #GP.
    mov eax, cr4
    or eax, CR4_PAE
    mov cr4, eax
    mov eax, boot_pml4
    mov cr3, eax
    mov ecx, IA32_EFER
    rdmsr
    or eax, EFER_LME
    test esi, CPUID_80000001_EDX_NX
    jz .efer
    or eax, EFER_NXE
.efer:
    wrmsr
    mov eax, cr0
    or eax, CR0_PG | CR0_WP
    mov cr0, eax                ; compatibility mode now, on an identity-mapped page
    jmp KERNEL_CODE_SELECTOR:long_mode

[BITS 64]
long_mode:
    mov ax, KERNEL_DATA_SELECTOR
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rax, kernel_start64     ; a 64-bit address: a near jump from here can't reach the top 2 GiB
    jmp rax

[BITS 32]
; No long mode: say so on the screen (and the debug console) and stop.
no_long_mode:
    mov esi, no_long_mode_message
    mov edi, VGA_TEXT
    mov ah, 0x4f                ; white on red
.screen:
    lodsb
    test al, al
    jz .screen_done
    stosw
    jmp .screen
.screen_done:
%if CONFIG_DEBUGCON
    mov esi, no_long_mode_message
.debugcon:
    lodsb
    test al, al
    jz .debugcon_done
    out DEBUGCON_PORT, al
    jmp .debugcon
.debugcon_done:
    mov al, 10
    out DEBUGCON_PORT, al
%endif
.halt:
    cli
    hlt
    jmp .halt

; The data of this code: also at its physical address (linker.ld puts it in .boot32), but in a
; section of its own, so no scan of the code reads it as instructions.
section .data.boot32 progbits alloc noexec nowrite align=8

no_long_mode_message:
    db "RorthOX x86-64 needs a 64-bit CPU", 0

; The long mode GDT, until the kernel builds its own. Accessed bits preset, so the CPU never writes
; this read-only section. 0x18 stays null: with no 32-bit user code segment, ring 3 can't switch to
; compatibility mode (where syscall goes to IA32_CSTAR); SYSRET needs only the number (Vol. 2B SYSRET).
align 8, db 0
boot_gdt:
    dq 0                        ; 0x00 null
boot_gdt_kernel_code:
    dq 0x00af9b000000ffff       ; 0x08 P, DPL 0, execute/read, L=1 D=0 (L=1 with D=1 is reserved, Vol. 3A 3.4.5.1)
boot_gdt_kernel_data:
    dq 0x00cf93000000ffff       ; 0x10 P, DPL 0, read/write, 4 KiB granularity, 32-bit
    dq 0                        ; 0x18 null
boot_gdt_user_data:
    dq 0x00cff3000000ffff       ; 0x20 P, DPL 3, read/write
boot_gdt_user_code:
    dq 0x00affb000000ffff       ; 0x28 P, DPL 3, execute/read, L=1 D=0
boot_gdt_end:
; Reject a mismatch with the configured selectors (kernel/arch/x86_64/config.mk).
times -(((boot_gdt_kernel_code - boot_gdt) != KERNEL_CODE_SELECTOR) || ((boot_gdt_kernel_data - boot_gdt) != KERNEL_DATA_SELECTOR)) db 0
times -(((boot_gdt_user_data - boot_gdt) | 3) != USER_DATA_SELECTOR || ((boot_gdt_user_code - boot_gdt) | 3) != USER_CODE_SELECTOR) db 0

boot_gdt_descriptor:
    dw boot_gdt_end - boot_gdt - 1
    dd boot_gdt

; The bootstrap page tables, at their physical address after .bss (linker.ld): the 64-bit code
; clears .bss while these are in CR3.
section .boot32.bss nobits alloc noexec write align=4096
boot_pml4:      resb 4096
boot_pdpt_low:  resb 4096
boot_pdpt_high: resb 4096
boot_pd:        resb 4096
boot_pt:        resb 4096
boot_tables_end:
