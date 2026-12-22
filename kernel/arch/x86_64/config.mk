# Long mode GDT: kernel code and data, a null slot at 0x18 (STAR[63:48]; SYSRET never loads it),
# user data, user code (the order SYSRET needs: data at 0x18 + 8, 64-bit code at + 16) and a 16-byte TSS.
KERNEL_CODE_SELECTOR = 0x08
KERNEL_DATA_SELECTOR = 0x10
USER_CODE_SELECTOR = 0x2b
USER_DATA_SELECTOR = 0x23
TSS_SELECTOR = 0x30
# The kernel runs in the top 2 GiB (-mcmodel=kernel): physical address p at p + this base.
KERNEL_VIRTUAL_BASE = 0xffffffff80000000
