# FAT16 layout (sectors):
#   sector 0                       boot sector with the BPB
#   sectors 1 .. RESERVED - 1      kernel.bin (KERNEL_SECTORS)
#   RESERVED ..                    FAT 1, FAT 2 (SECTORS_PER_FAT each), root directory, data
# The kernel size guard prevents truncation by the bootloader. The boot sector reads the kernel
# (KERNEL_SECTORS) to KERNEL_LOAD_ADDRESS in ATA READ SECTORS commands of at most 255 sectors each.
# The area must end below the boot stack (KERNEL_BOOT_STACK_TOP - KERNEL_BOOT_STACK_SIZE), and
# the BPB field holds at most 65535.
RESERVED_SECTORS = 512
SECTORS_PER_FAT = 32
SECTORS_PER_CLUSTER = 4
ROOT_DIR_ENTRIES = 512
TOTAL_SECTORS = 32968

# Logical disk sector (bytes; only 512 is supported)
SECTOR_SIZE = 512

# Default UTC timestamp for shipped files in the disk image (seconds since Unix epoch).
IMAGE_DATE_EPOCH = 946684800

# Physical kernel location and independent stacks (bytes)
KERNEL_LOAD_ADDRESS = 0x100000
KERNEL_BOOT_STACK_TOP = 0x200000
KERNEL_BOOT_STACK_SIZE = 0x10000
KERNEL_TSS_STACK_TOP = 0x600000
KERNEL_TSS_STACK_SIZE = 0x100000

# Where the boot sector leaves the BIOS memory map (INT 15h E820) for the kernel: a signature, a
# count and at most BOOT_MEMORY_MAP_ENTRIES entries of 24 bytes. It must lie in free conventional
# memory and end below 0x7000, under the boot sector's real-mode stack (boot.asm checks it).
BOOT_MEMORY_MAP_ADDRESS = 0x1000
BOOT_MEMORY_MAP_ENTRIES = 128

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

# Kernel/user syscall ABI numbers are in include/rorthox/syscalls.tbl.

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

# Bytes in a process's environment block (NAME=VALUE strings, each with its NUL; docs/processes.md).
ENVIRONMENT_SIZE = 1024
# The PATH the first programs get in their environment: directories separated by ';', each "<digit>:/...",
# no spaces. The read-only shipped programs come first. Syscalls 6 and 7 keep PROGRAM_SEARCH_PATHS.
DEFAULT_PATH = 0:/bin/;0:/

# Display identity and guest RAM (MiB)
RORTHOX_NAME = RorthOX
RORTHOX_VERSION = 0.11.0
QEMU_RAM_MIB = 128

# First of the 4 I/O ports of QEMU's isa-debug-exit device (syscall 27 and the test harness).
# 0 means no device: syscall 27 then never writes a port.
DEBUG_EXIT_PORT = 0xf4

# First of the 8 I/O ports of the 16550 UART the kernel log also goes to (COM1).
SERIAL_PORT = 0x3f8
