#include <kernel.h>
#include <stdint.h>
#include <stddef.h>
#include "include/kernel/tty.h" // Use that.
#include "include/kernel/sys.h" // Use that.
#include "include/kernel/time/pit.h"
#include "include/kernel/fpu.h"
#include "include/kernel/serial.h"
#include "include/kernel/klog.h"
#include "include/kernel/errname.h"
#include "include/kernel/protocol.h"
#include "include/kernel/init.h"
#include "include/kernel/stack_protector.h"
#include "include/kernel/assert.h"
#include "boot/args.h"
#include "boot/bootmem.h"
#include "interrupt/interrupt.h"
#include "arch/arch.h"
#include "io/io.h"
#include "memory/heap/kheap.h"
#include "memory/paging/paging.h"
#include "memory/memory.h"
#include "keyboard/keyboard.h"
#include "string/string.h"
#include "task/task.h"
#include "task/process.h"
#include "fs/file.h"
#include "disk/disk.h"
#include "fs/pparser.h"
#include "disk/streamer.h"
#include "config.h"
#include "include/kernel/kconfig.h"
#include "isr80h/trace.h"
#include "status.h"
#include "time/rtc/rtc.h"

static struct paging_4gb_chunk *kernel_chunk = 0;

void panic(const char *msg)
{
    PANIC(msg, __FILE__, __LINE__);
}

// switch the page directory to the kernel page directory
// including the registers
void kernel_page(void)
{
    arch_kernel_segments();
    paging_switch(kernel_chunk);
}

const struct paging_4gb_chunk *kernel_paging_chunk(void)
{
    return kernel_chunk;
}

// Both boot paths (the boot sector and GRUB) reach this from _start in kernel.asm.
// Runs with IF=0. No step may enable interrupts: the first IRQ arrives at the iret into the shell.
void kernel_main(void)
{
    terminal_initialize(KERNEL_BACKGROUND_COLOR); // first: panic() and every later step print through it

    // The descriptor tables and the ring-3 entry stack; a fault from here on reaches the panic report
    arch_cpu_init();
    KASSERT(__stack_chk_guard != 0 && (__stack_chk_guard & 0xff) == 0); // set by stack_guard_init (kernel.asm)
    serial_init();          // after idt_init, so a fault in it is reported; from here on the log also goes to COM1
    boot_args_init();       // before kheap_init, whose tables may cover the Multiboot information; sets the log level for the lines below
    klog_info("kernel", "%s %s, %s build (-O%s)", RORTHOX_NAME, RORTHOX_VERSION, RORTHOX_PROFILE, RORTHOX_OPT_LEVEL);
    boot_memmap_init();       // before kheap_init too, which builds the heap from it; panics with no usable memory
    kheap_init(&boot_memmap); // before anything that allocates; its table lies under the boot-time map
    arch_mm_init(&boot_memmap); // x86-64: the kernel's own page tables, from the heap
#if IS_ENABLED(CONFIG_TEST_HOOKS)
    if (boot_test_fault)
    {
        arch_test_fault(boot_test_fault); // fault=: the exception path on the kernel's own page tables (x86-64)
    }
#endif
    if (!arch_boot_continue())
    {
        protocol_line(PROTOCOL_HALT, "early", 0);
        PAUSE();
    }
    do_initcalls();           // needs the heap; pit_init, fs_init, keyboard_init, disk_search_and_init (only the disk probe allocates)

    // Needs the heap; kernel_chunk must be set before the first interrupt from ring 3 (kernel_page)
    kernel_chunk = paging_new_4gb(PAGING_IS_WRITEABLE | PAGING_IS_PRESENT);
    if (!kernel_chunk)
    {
        panic("Failed to set up kernel paging");
    }
    paging_switch(kernel_chunk);
    enable_paging();
    klog_debug("kernel", "paging on");

    arch_fpu_init(); // before the first task_switch, which task_run_first_ever_task below runs (FXRSTOR faults with CR0.EM or TS set); keeps PG/WP

    protocol_line(PROTOCOL_PROFILE, RORTHOX_PROFILE, 0);

    // Needs the heap, fs, disk and paging. A shell on each console, console 1's first: it is
    // the first program (slot 0, pid 1), the first task that runs, and its keys come first.
    for (int console = 0; console < RORTHOX_CONSOLES; console++)
    {
        struct process *process = 0;
        int res = process_load_console("0:/shell.elf", &process, console, RORTHOX_PLEDGE_ALL); // the shells may make every call
        if (res != RORTHOX_ALL_OK)
        {
            klog_err("kernel", "shell.elf: %s (%d, %s)", errname(res), res, errmsg(res)); // the panic report's log tail says why
            panic("Failed to load shell.elf\n");
        }
        trace_process_start(process, 0); // strace=shell.elf traces the shells too
    }

    printc(";- >", VGA_COLOR_LIGHT_CYAN);
    printf("%s", __TIMESTAMP__);
    printc("< -;\n", VGA_COLOR_LIGHT_MAGENTA);
    printtime();

    disk_enable_interrupts();   // after the last boot disk read (the shell load); IRQ 14 can come from the iret below on
    task_run_first_ever_task(); // last: the iret into the shell sets IF=1; never returns
}


/*
General Resources:
    https://wiki.osdev.org/Tutorials

Getting To Ring 3:
    https://wiki.osdev.org/Getting_to_Ring_3

GDT:
    https://wiki.osdev.org/GDT_Tutorial
    https://wiki.osdev.org/Global_Descriptor_Table

Counter:
    git ls-files | xargs wc -l
*/