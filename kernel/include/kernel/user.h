#ifndef _KERNEL_USER_H
#define _KERNEL_USER_H

#include <stdint.h>

// An address in a program's address space, as wide as the arch's pointers. The kernel never
// dereferences one: it reaches the bytes through the checked copies (task.h). A page the kernel
// allocates for a program is mapped at its physical address (virt_to_phys, <asm/page.h>), so
// where the kernel sees memory through a direct map its pointer and the program's address of the
// same bytes differ.
typedef uintptr_t user_addr_t;

#endif // !_KERNEL_USER_H
