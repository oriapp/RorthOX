#include "tss.h"
#include "config.h"
#include "memory/memory.h"

// Writable and non-static: the CPU reads esp0/ss0 from it on every interrupt from ring 3, and the debug
// tests find it by name.
struct tss tss;

// Fills the TSS and loads the task register with its GDT slot. The kernel never switches tasks in hardware:
// the TSS only gives the CPU the kernel stack (SS0:ESP0) for interrupts and syscalls from ring 3.
// Once, from kernel_main, after gdt_init: ltr needs the TSS descriptor in the loaded GDT (#GP past the
// GDT limit), marks it busy, and a second ltr on the busy descriptor is #GP.
void tss_init(void)
{
    memset(&tss, 0x00, sizeof(tss));
    // The top of kernel stack slot 0 (task.h). task_switch sets each task's own slot before it runs.
    tss.esp0 = RORTHOX_KERNEL_TSS_STACK_TOP;
    tss.ss0 = KERNEL_DATA_SELECTOR;
    // No I/O permission bitmap: the map base is past the TSS limit, so ring 3 port I/O faults
    tss.iomap_base = sizeof(tss);

    tss_load(RORTHOX_TSS_SELECTOR);
}
