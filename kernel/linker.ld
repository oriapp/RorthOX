ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)
INCLUDE rorthox-config.ld
SECTIONS
{   
    /* 
    ALIGN(4096) is aligment by the sections themselves
    Specify the alignment of each section within the executable image.
    */
    . = KERNEL_LOAD_ADDRESS;
    .text : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        *(.text .text.*)
    }

    .asm : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        *(.asm)
    }

    .rodata : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        *(.rodata .rodata.*)

        /* The initcall table (kernel/include/kernel/init.h): 8-byte entries, level 1 to 7,
           link order inside a level. ALIGN first: .rodata may end on any byte. */
        . = ALIGN(4);
        __initcall_start = .;
        KEEP(*(.initcall1.init))
        KEEP(*(.initcall2.init))
        KEEP(*(.initcall3.init))
        KEEP(*(.initcall4.init))
        KEEP(*(.initcall5.init))
        KEEP(*(.initcall6.init))
        KEEP(*(.initcall7.init))
        . = ALIGN(4);
        __initcall_end = .;
    }

    .data : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        *(.data .data.*)
    }

    /* _start clears [__bss_start, __bss_end) before any C code runs */
    .bss : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        __bss_end = .;
    }
}

/* struct initcall (include/kernel/init.h) is 8 bytes; do_initcalls walks the table in those steps. */
ASSERT((__initcall_end - __initcall_start) % 8 == 0, "the initcall table must hold whole 8-byte entries")

/* The boot sector jumps to KERNEL_LOAD_ADDRESS, and the Multiboot header's
   load_addr says file offset 0 is loaded there. The header must be 32-bit
   aligned and lie entirely within the first 8192 bytes of the file. */
ASSERT(__bss_end <= KERNEL_BOOT_STACK_TOP - KERNEL_BOOT_STACK_SIZE, ".bss overlaps the boot stack")
ASSERT(_start == KERNEL_LOAD_ADDRESS, "_start must be at KERNEL_LOAD_ADDRESS")
ASSERT(multiboot_header % 4 == 0, "Multiboot header must be 4-byte aligned")
ASSERT(multiboot_header >= KERNEL_LOAD_ADDRESS && multiboot_header + 32 <= KERNEL_LOAD_ADDRESS + 8192, "Multiboot header must be in the first 8192 bytes")
