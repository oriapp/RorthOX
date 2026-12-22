ENTRY(_start)
INCLUDE rorthox-config.ld
SECTIONS
{
    . = PROGRAM_LOAD_ADDRESS; /* User Programs (Program virtual address) */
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
    }

    .data : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        *(.data .data.*)
    }

    .bss : ALIGN(4096) /* Aligned to 4096 bytes */
    {
        *(COMMON)
        *(.bss .bss.*)
    }
}