#ifndef CONFIG_H
#define CONFIG_H
#include "rorthox-config.h"

// The kernel heap hands out memory in blocks of one page (kernel/memory/heap)
#define RORTHOX_HEAP_BLOCK_SIZE 4096

#define RORTHOX_MAX_FILESYSTEMS 12
#define RORTHOX_MAX_FILE_DESCRIPTORS 512

#define RORTHOX_MAX_PATH 108

#define RORTHOX_TOTAL_GDT_SEGMENTS 6 // null segment, kernel code, and kernel data

#define RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_END (RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START - USER_PROGRAM_STACK_SIZE)

#define RORTHOX_MAX_PROGRAM_ALLOCATIONS 1024
// Four console shells (one per console) and twelve programs. The TSS stack region holds
// exactly 16 kernel stacks (task.h).
#define RORTHOX_MAX_PROCESSES 16

// Virtual consoles (Alt+F1 to Alt+F4), each with its own screen, keyboard owner and shell
#define RORTHOX_CONSOLES 4

#define RORTHOX_KEYBOARD_BUFFER_SIZE 1024
#endif