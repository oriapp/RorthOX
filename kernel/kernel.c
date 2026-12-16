#include <kernel.h>
#include <stdint.h>
#include <stddef.h>
#include "include/kernel/tty.h" // Use that.
#include "include/kernel/sys.h" // Use that.
#include "include/kernel/time/pit.h"
#include "include/kernel/fpu.h"
#include "include/kernel/serial.h"
#include "include/kernel/klog.h"
#include "boot/args.h"
#include "idt/idt.h"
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
#include "task/tss.h"
#include "gdt/gdt.h"
#include "config.h"
#include "include/kernel/kconfig.h"
#include "status.h"
#include "time/rtc/rtc.h"

// #define UNUSED(x) (void)(x)

static struct paging_4gb_chunk *kernel_chunk = 0;

void panic(const char *msg)
{
    PANIC(msg, __FILE__, __LINE__);
}

// switch the page directory to the kernel page directory
// including the registers
void kernel_page()
{
    kernel_registers();
    paging_switch(kernel_chunk);
}

void cas()
{
    kernel_main();
}

// Both boot paths (the boot sector and GRUB) reach this from _start in kernel.asm.
// Runs with IF=0. No step may enable interrupts: the first IRQ arrives at the iret into the shell.
void kernel_main()
{
    terminal_initialize(KERNEL_BACKGROUND_COLOR); // first: panic() and every later step print through it
    // print("Hello World!\n");
    // video_mem[0] = 0x0341;  // This is reversed because endianness
    // video_mem[0] = terminal_make_char('B', 15);
    // Read mote about endianness: https://en.wikipedia.org/wiki/Endianness

    gdt_init();             // kernel GDT with the TSS slot; tss_init's ltr needs it (#GP past the GDT limit)
    idt_init();             // needs only selector 0x08 and static tables; a fault from here on reaches the panic report
    serial_init();          // after idt_init, so a fault in it is reported; from here on the log also goes to COM1
    boot_args_init();       // before kheap_init, which overwrites QEMU's Multiboot information; sets the log level for the lines below
    klog_info("kernel", "%s %s, %s build", RORTHOX_NAME, RORTHOX_VERSION, RORTHOX_PROFILE);
    kheap_init();           // before anything that allocates: the disk's FAT16 resolve, paging, the shell load
    fs_init();              // registers FAT16; disk_search_and_init resolves the disk's filesystem through it
    disk_search_and_init(); // needs the heap and fs_init (the FAT16 resolve allocates and reads sectors)
    if (disk_get(0)->filesystem)
    {
        klog_info("fs", "disk 0: %s", disk_get(0)->filesystem->name);
    }
    else
    {
        klog_warn("fs", "disk 0: no filesystem");
    }
    pit_init();             // IRQ0 callback and PIT rate; IRQ0 waits in the PIC until IF=1
    tss_init();             // needs gdt_init; ring-3 interrupts load SS0:ESP0 from it, so before the first task

    // Needs the heap; kernel_chunk must be set before the first interrupt from ring 3 (kernel_page)
    kernel_chunk = paging_new_4gb(PAGING_IS_WRITEABLE | PAGING_IS_PRESENT);
    if (!kernel_chunk)
    {
        panic("Failed to set up kernel paging");
    }
    paging_switch(kernel_chunk);
    enable_paging();
    klog_debug("kernel", "paging on");

    fpu_init();             // before the first task_switch, which process_load_switch below runs (FXRSTOR faults with CR0.EM or TS set); keeps PG/WP
    keyboard_init();        // IRQ1 callback; IRQ1 waits in the PIC until IF=1

    if (IS_ENABLED(CONFIG_TEST_HOOKS))
    {
        dbg_puts("# profile " RORTHOX_PROFILE "\n");
    }

    // Needs the heap, fs, disk and paging
    struct process *process = 0;
    int res = process_load_switch("0:/shell.elf", &process);
    if (res != RORTHOX_ALL_OK)
    {
        panic("Failed to load shell.elf\n");
    }

    // int fd = fopen("0:/hello.txt", "r");
    // if (fd)
    // {
    //     struct file_stat s;
    //     char buff[26];
    //     fread(buff, 26, 1, fd);
    //     print(buff);
    //     print("Lol\n");
    //     fstat(fd, &s);
    //     fclose(fd);
    // }

    printc(";- >", VGA_COLOR_LIGHT_CYAN);
    printf("%s", __TIMESTAMP__);
    printc("< -;\n", VGA_COLOR_LIGHT_MAGENTA);
    printtime();

    // print(gettime());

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