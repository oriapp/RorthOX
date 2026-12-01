# FAT16 layout (sectors):
#   sector 0                       boot sector with the BPB
#   sectors 1 .. RESERVED - 1      kernel.bin (KERNEL_SECTORS)
#   RESERVED ..                    FAT 1, FAT 2 (SECTORS_PER_FAT each), root directory, data
# The kernel size guard prevents truncation by the bootloader.
RESERVED_SECTORS = 200
SECTORS_PER_FAT = 32
SECTORS_PER_CLUSTER = 4
ROOT_DIR_ENTRIES = 512
TOTAL_SECTORS = 32968

# Logical disk sector (bytes; only 512 is supported)
SECTOR_SIZE = 512

# Physical kernel location and independent stacks (bytes)
KERNEL_LOAD_ADDRESS = 0x100000
KERNEL_BOOT_STACK_TOP = 0x200000
KERNEL_TSS_STACK_TOP = 0x600000
KERNEL_TSS_STACK_SIZE = 0x100000

# User virtual addresses and stack extent (bytes)
PROGRAM_LOAD_ADDRESS = 0x400000
# Exclusive program load limit; keep mappings below the kernel entry-stack reservation.
PROGRAM_LOAD_LIMIT = 0x500000
USER_STACK_TOP = 0x3FF000
USER_STACK_SIZE = 16384

# Selectors follow the GDT slot order in kernel/kernel.c.
# GDT selectors and syscall interrupt vector
KERNEL_CODE_SELECTOR = 0x08
KERNEL_DATA_SELECTOR = 0x10
USER_CODE_SELECTOR = 0x1b
USER_DATA_SELECTOR = 0x23
TSS_SELECTOR = 0x28
SYSCALL_VECTOR = 0x80
PIC_MASTER_VECTOR_BASE = 0x20
PIC_SLAVE_VECTOR_BASE = 0x28
# x86 has 256 interrupt vectors; the build rejects any other count.
TOTAL_INTERRUPTS = 256

# Kernel/user syscall ABI numbers
SYSCALL_SUM = 0
SYSCALL_PRINT = 1
SYSCALL_GETKEY = 2
SYSCALL_PUTCHAR = 3
SYSCALL_MALLOC = 4
SYSCALL_FREE = 5
SYSCALL_PROCESS_LOAD_START = 6
SYSCALL_INVOKE_SYSTEM_COMMAND = 7
SYSCALL_GET_PROGRAM_ARGUMENTS = 8
SYSCALL_EXIT = 9
SYSCALL_PRINTC = 10
SYSCALL_TERMINAL_MOVE_CURSOR = 11
SYSCALL_SLEEP = 12
SYSCALL_FILE_OPEN = 13
SYSCALL_FILE_READ = 14
SYSCALL_FILE_WRITE = 15
SYSCALL_FILE_SEEK = 16
SYSCALL_FILE_STAT = 17
SYSCALL_FILE_CLOSE = 18
SYSCALL_GET_TICKS = 19
SYSCALL_UNLINK = 20
SYSCALL_RENAME = 21
SYSCALL_MKDIR = 22
SYSCALL_RMDIR = 23
SYSCALL_READDIR = 24
SYSCALL_OPEN_LONG = 25
SYSCALL_DEBUG_WRITE = 26
SYSCALL_DEBUG_EXIT = 27

# Dedicated navigation and editing keys (outside the byte-valued key range).
KEY_UP = 0x100
KEY_DOWN = 0x101
KEY_LEFT = 0x102
KEY_RIGHT = 0x103
KEY_HOME = 0x104
KEY_END = 0x105
KEY_INSERT = 0x106
KEY_DELETE = 0x107
KEY_PAGE_UP = 0x108
KEY_PAGE_DOWN = 0x109

# Bytes in the kernel/user command-argument field (including the terminator)
COMMAND_ARGUMENT_SIZE = 512
# Includes the program name.
MAX_COMMAND_ARGUMENTS = 32

# Per-process allocation budget and maximum retained ELF file buffer (bytes; whole heap pages).
PROCESS_HEAP_LIMIT_BYTES = 8388608
ELF_FILE_LIMIT_BYTES = 8388608

# Ordered directories searched for bare program names.
PROGRAM_SEARCH_PATHS = 0:/ 0:/bin/

# Display identity and guest RAM (MiB)
RORTHOX_NAME = RorthOX
RORTHOX_VERSION = 1.0.0
QEMU_RAM_MIB = 128

# First of the 4 I/O ports of QEMU's isa-debug-exit device (syscall 27 and the test harness).
# 0 means no device: syscall 27 then never writes a port.
DEBUG_EXIT_PORT = 0xf4
