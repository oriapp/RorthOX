ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)
INCLUDE rorthox-config.ld
SECTIONS
{
    /* The 32-bit entry code runs before paging, at its physical address. */
    . = KERNEL_LOAD_ADDRESS;
    .boot32 : ALIGN(4096)
    {
        *(.boot32)
        *(.data.boot32)
    }

    /* The rest runs in the top 2 GiB (-mcmodel=kernel) and is loaded right after .boot32:
       physical address p is at KERNEL_VIRTUAL_BASE + p. Each section starts on a page, so
       paging can give each its own permissions. */
    . = ALIGN(4096) + KERNEL_VIRTUAL_BASE;
    .text : AT(ADDR(.text) - KERNEL_VIRTUAL_BASE) ALIGN(4096)
    {
        *(.text .text.*)
    }

    .asm : AT(ADDR(.asm) - KERNEL_VIRTUAL_BASE) ALIGN(4096)
    {
        *(.asm)
    }

    .rodata : AT(ADDR(.rodata) - KERNEL_VIRTUAL_BASE) ALIGN(4096)
    {
        *(.rodata .rodata.*)

        /* The initcall table (kernel/include/kernel/init.h): 16-byte entries here, level 1 to
           7, link order inside a level. */
        . = ALIGN(8);
        __initcall_start = .;
        KEEP(*(.initcall1.init))
        KEEP(*(.initcall2.init))
        KEEP(*(.initcall3.init))
        KEEP(*(.initcall4.init))
        KEEP(*(.initcall5.init))
        KEEP(*(.initcall6.init))
        KEEP(*(.initcall7.init))
        . = ALIGN(8);
        __initcall_end = .;
    }

    .data : AT(ADDR(.data) - KERNEL_VIRTUAL_BASE) ALIGN(4096)
    {
        *(.data .data.*)
    }

    .bss : AT(ADDR(.bss) - KERNEL_VIRTUAL_BASE) ALIGN(4096)
    {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        __bss_end = .;
    }

    /* The bootstrap page tables (boot32.asm): filled with paging off, so at their physical
       address, right after .bss, which kernel.asm clears while they are in CR3. No bytes in
       kernel.bin; boot32.asm zeroes them itself. */
    . = ALIGN(4096) - KERNEL_VIRTUAL_BASE;
    .boot32.bss (NOLOAD) : AT(ADDR(.boot32.bss)) ALIGN(4096)
    {
        *(.boot32.bss)
    }
    __boot32_bss_end = .;
}

/* boot32.asm stores the Multiboot information's address with paging off. */
multiboot_info_addr_phys = multiboot_info_addr - KERNEL_VIRTUAL_BASE;

/* The kernel's code (.text and .asm), for the panic report's check of return addresses
   (panic.c). Absolute symbols, so no tool names a function after them. */
__text_start = ABSOLUTE(ADDR(.text));
__text_end = ABSOLUTE(ADDR(.asm) + SIZEOF(.asm));

ASSERT((__initcall_end - __initcall_start) % 16 == 0, "the initcall table must hold whole 16-byte entries")

/* The boot sector jumps to KERNEL_LOAD_ADDRESS. A Multiboot header must be 32-bit aligned and
   lie entirely within the first 8192 bytes of the file. The page right under the boot stack is
   left out of the bootstrap map (boot32.asm), so nothing may be there. */
ASSERT(__boot32_bss_end <= KERNEL_BOOT_STACK_TOP - KERNEL_BOOT_STACK_SIZE - 4096, ".bss or the bootstrap page tables overlap the boot stack or the page under it")
ASSERT(_start == KERNEL_LOAD_ADDRESS, "_start must be at KERNEL_LOAD_ADDRESS")
ASSERT(DEFINED(multiboot_header) ? multiboot_header % 4 == 0 : 1, "Multiboot header must be 4-byte aligned")
ASSERT(DEFINED(multiboot_header) ? multiboot_header >= KERNEL_LOAD_ADDRESS && multiboot_header + 32 <= KERNEL_LOAD_ADDRESS + 8192 : 1, "Multiboot header must be in the first 8192 bytes")
