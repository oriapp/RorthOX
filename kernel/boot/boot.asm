ORG 0x7c00
BITS 16

; Disk layout comes from config.mk through the build include.
%include "rorthox-config.inc"
; The kernel is stored right after the boot sector and fills the rest of the reserved area.
%ifndef RESERVED_SECTORS
%fatal "RESERVED_SECTORS is not defined (build with make)"
%endif
%ifndef SECTORS_PER_FAT
%fatal "SECTORS_PER_FAT is not defined (build with make)"
%endif
; The kernel must land between KERNEL_LOAD_ADDRESS and the bottom of the boot stack (same rule as the Makefile).
%if KERNEL_SECTORS < 1 || KERNEL_LOAD_ADDRESS + KERNEL_SECTORS * SECTOR_SIZE > KERNEL_BOOT_STACK_TOP - KERNEL_BOOT_STACK_SIZE
%fatal "the kernel area must be at least 1 sector and end below the boot stack"
%endif

; One READ SECTORS command moves at most this many sectors. The sector count register is
; 8 bits and 0 there means 256, so a chunk is 1 to 255 sectors.
ATA_MAX_SECTORS equ 255
%if ATA_MAX_SECTORS < 1 || ATA_MAX_SECTORS > 255
%fatal "ATA_MAX_SECTORS must be 1 to 255"
%endif
; Status polls before a wait gives up: about 30 s at roughly 1 us per port read, the time a
; drive may take to spin up or recover.
ATA_POLLS equ 0x2000000
; Status register bits (ATA-6 section 7.15)
ATA_BSY equ 0x80
ATA_DF  equ 0x20
ATA_DRQ equ 0x08
ATA_ERR equ 0x01

CODE_SEG equ gdt_code - gdt_start
DATA_SEG equ gdt_data - gdt_start

; A20 test: a dword in free conventional memory and its alias 1 MiB higher
A20_PROBE equ 0x500
A20_TRIES equ 0x10000

; The BIOS memory map (INT 15h, EAX = E820h; ACPI 6.5 section 15.1, "INT 15H, E820H - Query
; System Address Map"), read while real mode can still call the BIOS. The kernel finds it at
; BOOT_MEMORY_MAP_ADDRESS (kernel/boot/bootmem.c reads the same layout): dword signature "E820",
; dword count, then count entries of qword base, qword length, dword type and dword ACPI 3.0
; extended attributes.
MEMORY_MAP_COUNT equ BOOT_MEMORY_MAP_ADDRESS + 4
MEMORY_MAP_ENTRY equ BOOT_MEMORY_MAP_ADDRESS + 8
MEMORY_MAP_ENTRY_SIZE equ 24
MEMORY_MAP_END equ MEMORY_MAP_ENTRY + BOOT_MEMORY_MAP_ENTRIES * MEMORY_MAP_ENTRY_SIZE
SMAP equ 0x534D4150     ; 'SMAP' as the call wants it in EDX and returns it in EAX
; Free conventional memory: past the BIOS data area and the A20 probe, and below the real-mode
; stack under 0x7C00, which the BIOS call itself uses.
%if BOOT_MEMORY_MAP_ENTRIES < 1 || BOOT_MEMORY_MAP_ADDRESS < A20_PROBE + 4 || MEMORY_MAP_END > 0x7000
%fatal "the memory map must hold 1 or more entries and lie in [A20_PROBE + 4, 0x7000)"
%endif


jmp short start
nop

; times 33 db 0 ; Here will be in the future the filesystem
; FAT16 header

; Name fields in the BPB have a fixed width and are padded with spaces, not NUL-terminated.
%define OEM_ID          'RORTHOX '      ; 8 bytes
%define VOLUME_LABEL    'RORTHOX    '   ; 11 bytes
%define SYSTEM_ID       'FAT16   '      ; 8 bytes
%strlen OEM_ID_LEN OEM_ID
%if OEM_ID_LEN != 8
%fatal "OEM_ID must be exactly 8 bytes"
%endif
%strlen VOLUME_LABEL_LEN VOLUME_LABEL
%if VOLUME_LABEL_LEN != 11
%fatal "VOLUME_LABEL must be exactly 11 bytes"
%endif
%strlen SYSTEM_ID_LEN SYSTEM_ID
%if SYSTEM_ID_LEN != 8
%fatal "SYSTEM_ID must be exactly 8 bytes"
%endif

OEMIdentifier           db OEM_ID
BytesPerSector          dw SECTOR_SIZE
SectorsPerCluster       db SECTORS_PER_CLUSTER
ReservedSectors         dw RESERVED_SECTORS
FATCopies               db 0x02
RootDirEntries          dw ROOT_DIR_ENTRIES
NumSectors              dw TOTAL_SECTORS
MediaType               db 0xF8
SectorsPerFat           dw SECTORS_PER_FAT
SectorsPerTrack         dw 0x20
NumberOfHeads           dw 0x40
HiddenSectors           dd 0x00
SectorsBig              dd 0x00

; Extended BPB (Dos 4.0)
DriveNumber             db 0x80
WinNTBit                db 0x00
Signature               db 0x29
VolumeID                dd 0xD105
VolumeIDString          db VOLUME_LABEL
SystemIDString          db SYSTEM_ID

; The BPB fields must sit at their standard offsets: fail the build if anything moved.
; (A negative TIMES count is an assembly error.)
times -((OEMIdentifier - $$) != 0x03) db 0
times -((VolumeIDString - $$) != 0x2B) db 0
times -((SystemIDString - $$) != 0x36) db 0
times -(($ - $$) != 0x3E) db 0



start:
    jmp 0: step2

step2:

    cli ;   Clear Interrupts
    mov ax, 0x00
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7c00
    sti ;   Enable Interrupts

    ; Read the memory map, one entry per call. EAX, EDX and ECX are loaded for every call: EAX
    ; comes back as 'SMAP' and some BIOSes change EDX. The attribute dword of each slot is set to 1
    ; (bit 0: the entry is valid) first, because a BIOS that returns only 20 bytes (ECX = 20, as
    ; SeaBIOS does) leaves it alone. The loop stops on CF (an error, or the call after the last
    ; entry on some BIOSes), on EAX != 'SMAP' (the entries read so far stay), when EBX comes back 0
    ; (that was the last entry) and when the map is full. ES:DI comes back unchanged (same
    ; section). A BIOS without E820 leaves a count of 0, and the kernel stops with a panic.
    xor ebx, ebx        ;   Continuation value: 0 = the first entry
    mov [MEMORY_MAP_COUNT], ebx
    mov di, MEMORY_MAP_ENTRY ; ES:DI = the next slot (ES = 0)
.e820_next:
    mov eax, 0xE820
    mov edx, SMAP
    mov ecx, MEMORY_MAP_ENTRY_SIZE
    mov dword [di + 20], 1
    int 0x15
    jc .e820_done
    cmp eax, SMAP
    jne .e820_done
    inc word [MEMORY_MAP_COUNT]
    add di, MEMORY_MAP_ENTRY_SIZE
    test ebx, ebx
    jz .e820_done
    cmp di, MEMORY_MAP_END
    jb .e820_next
.e820_done:
    mov dword [BOOT_MEMORY_MAP_ADDRESS], 'E820'

.load_protected:
    cli
    lgdt[gdt_descriptor]
    mov eax, cr0
    or eax, 0x1
    mov cr0, eax
    jmp CODE_SEG: load32    ;   jmp 0x08: laod32


;   GDT
gdt_start:
gdt_null:
    dd 0x0
    dd 0x0
    ; 64 bits of 0

; offset 0x8
gdt_code:       ;   CS SHOULD POINT TO THIS
    dw 0xffff   ;   Segment limit 0-15 bits
    dw 0        ;   Base first 0-15 bits
    db 0        ;   Base 16-23 bits
    db 0x9a     ;   Access byte
    db 11001111b    ; High 4 bit flags and the low 4 bit flags
    db 0        ;   Base 24 - 31 bits


;   offset 0x10
gdt_data:       ;   DS, SS, ES, FS, GS
    dw 0xffff   ;   Segment limit 0-15 bits
    dw 0        ;   Base first 0-15 bits
    db 0        ;   Base 16-23 bits
    db 0x92     ;   Access byte
    db 11001111b    ; High 4 bit flags and the low 4 bit flags
    db 0        ;   Base 24 - 31 bits

gdt_end:
; Reject a mismatch between the boot and kernel GDT layouts.
times -((CODE_SEG != KERNEL_CODE_SELECTOR) || (DATA_SEG != KERNEL_DATA_SELECTOR)) db 0

gdt_descriptor:
    dw gdt_end - gdt_start - 1  ;   Size of the descriptor
    dd gdt_start

[BITS 32]
load32:
    ; The far jump reloaded only CS. DS, ES and SS still hold real-mode segments
    ; with a 64 KiB limit, and rep insw below writes ES:EDI at 1 MiB. Real CPUs
    ; and KVM check that limit (#GP, and with no IDT a triple fault); QEMU's TCG
    ; doesn't, so load the flat data segment everywhere first.
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x7c00     ;   Same boot stack, now with all 32 bits set
    cld                 ;   rep insw must count EDI up; the BIOS doesn't promise DF=0

    ; With the A20 gate off, address bit 20 is forced to 0 and the copy to 1 MiB
    ; would wrap onto this code. Most BIOSes (SeaBIOS too) leave A20 on, so only
    ; write port 0x92 (System Control Port A: bit 1 = A20, bit 0 = fast reset,
    ; keep it 0) while the memory test still sees the wrap. If A20 stays off,
    ; halt here rather than load the kernel over this code.
    mov esi, A20_PROBE
    lea edi, [esi + 0x100000]
    mov ecx, A20_TRIES
.a20_check:
    mov [esi], esi      ;   Each probe holds its own address. With A20 off
    mov [edi], edi      ;   the second write lands on the first probe
    cmp [esi], esi
    je .a20_on
    in al, 0x92
    or al, 2
    and al, 0xfe
    out 0x92, al
    loop .a20_check
.a20_failed:
    hlt
    jmp .a20_failed

.a20_on:
    ; Read the kernel area (LBA 1 .. KERNEL_SECTORS) to KERNEL_LOAD_ADDRESS in
    ; chunks of at most ATA_MAX_SECTORS, one READ SECTORS command each.
    mov esi, 1          ;   Next LBA; sector 0 is the boot sector
    mov ebp, KERNEL_SECTORS ; Sectors still to read
    mov edi, KERNEL_LOAD_ADDRESS ; rep insw carries EDI on from chunk to chunk
    ; Select the primary master once, so the first status wait polls the drive
    ; the commands go to (the BIOS may have left the other one selected).
    mov dx, 0x1F6
    mov al, 0xE0
    out dx, al
.next_chunk:
    mov ecx, ATA_MAX_SECTORS
    cmp ebp, ecx
    jae .read_chunk
    mov ecx, ebp        ;   Last chunk: 1 .. ATA_MAX_SECTORS - 1 sectors, never 0
.read_chunk:
    sub ebp, ecx
    call ata_lba_read
    test ebp, ebp
    jnz .next_chunk
    jmp CODE_SEG: KERNEL_LOAD_ADDRESS

; Read ECX (1 .. 255) sectors from LBA ESI to ES:EDI with one READ SECTORS (0x20,
; PIO data-in). Returns with ESI and EDI past what it read; changes EAX, EBX, ECX
; and EDX. Any error or timeout ends in boot_error.
ata_lba_read:
    ; The registers and the command may only be written with BSY = 0 and DRQ = 0
    ; (ATA-6); QEMU ignores a command written while either is set.
    push ecx
    mov bl, ATA_BSY | ATA_DRQ
    call ata_wait
    pop ecx
    mov dx, 0x1F2
    mov al, cl
    out dx, al          ;   0x1F2 sector count
    mov eax, esi
    add esi, ecx
    inc edx
    out dx, al          ;   0x1F3 LBA 0-7
    inc edx
    shr eax, 8
    out dx, al          ;   0x1F4 LBA 8-15
    inc edx
    shr eax, 8
    out dx, al          ;   0x1F5 LBA 16-23
    inc edx
    shr eax, 8
    or al, 0xE0         ;   LBA mode, master, LBA 24-27
    out dx, al          ;   0x1F6
    inc edx
    mov al, 0x20
    out dx, al          ;   0x1F7 READ SECTORS

.next_sector:
    ; One data block per sector: wait for BSY = 0, then the drive must show
    ; DRQ = 1 with ERR = 0 and DF = 0 (ATA-6 section 9.5, PIO data-in).
    push ecx
    mov bl, ATA_BSY
    call ata_wait
    and al, ATA_ERR | ATA_DF | ATA_DRQ
    cmp al, ATA_DRQ
    jne boot_error
    mov ecx, SECTOR_SIZE / 2    ; one sector in words
    mov dx, 0x1F0
    rep insw            ;   256 words from the data port to ES:EDI
    pop ecx
    loop .next_sector
    ret

; Wait until the Status bits in BL are all 0 and return the status in AL.
; First read Alternate Status 4 times and drop the value: the drive may take
; 400 ns after a command or a data block before Status is valid (ATA-6 section
; 9), and this read doesn't clear a pending interrupt. Give up after ATA_POLLS
; reads (a dead drive, or no drive: a floating bus reads 0xFF). Changes ECX
; and EDX.
ata_wait:
    mov dx, 0x3F6
    in al, dx
    in al, dx
    in al, dx
    in al, dx
    mov dx, 0x1F7
    mov ecx, ATA_POLLS
.poll:
    in al, dx
    test al, bl
    loopnz .poll        ;   ECX - 1, again while a bit is set and ECX != 0
    jnz boot_error      ;   Still set after the last poll
    ret

; A failed or timed-out read: show "BE" (boot error, white on red) in the top
; left corner and stop.
boot_error:
    mov dword [0xB8000], 0x4F454F42
.halt:
    cli
    hlt
    jmp .halt

times 510-($ - $$) db 0
dw 0xAA55


; Resource: Filesystem
; https://wiki.osdev.org/FAT
; FAT16 Boot Sector: 
; http://www.maverick-os.dk/FileSystemFormats/FAT16_FileSystem.html

;   gdb
;   target remote | qemu-system-x86_64 -hda boot.bin -S -gdb stdio
; c - to continue
; Hold "control + c" and we can see where is the program curentlly executing.
; layout asm
; info registers