# Selectors follow the GDT slot order in kernel/arch/i686/gdt/gdt.c.
KERNEL_CODE_SELECTOR = 0x08
KERNEL_DATA_SELECTOR = 0x10
USER_CODE_SELECTOR = 0x1b
USER_DATA_SELECTOR = 0x23
TSS_SELECTOR = 0x28
# The kernel runs at its physical address.
KERNEL_VIRTUAL_BASE = 0
