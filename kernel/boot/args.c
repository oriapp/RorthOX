// Boot arguments from the Multiboot command line (GRUB's "multiboot /boot/kernel.bin <args>",
// QEMU's -kernel ... -append "<args>"). The boot sector path has none.
#include <stdint.h>
#include <asm/page.h>
#include "boot/args.h"
#include "include/kernel/klog.h"
#include "include/kernel/init.h"

// kernel.asm: multiboot_entry stores EBX here once EAX holds the Multiboot boot magic. In .data,
// not .bss: kernel_boot_init clears .bss after the store. The boot sector path never writes it,
// so it stays 0.
__attribute__((section(".data"))) uint32_t multiboot_info_addr = 0;

#if IS_ENABLED(CONFIG_SYSCALL_TRACE)
char boot_args_strace[BOOT_ARGS_STRACE_SIZE];
#endif
#if IS_ENABLED(CONFIG_TEST_HOOKS)
uint32_t ata_slow_kcycles;
int boot_test_fault;
#endif

// The bytes of the Multiboot information read here: flags up to and including cmdline.
#define BOOT_INFO_BYTES ((MULTIBOOT_INFO_CMDLINE_FIELD + 1) * 4)

void boot_args_init(void)
{
    uint32_t info = multiboot_info_addr;
    uint32_t flags;
    uint32_t cmdline;
    struct boot_args args;
    char line[BOOT_ARGS_SIZE];
    volatile char *clear = line;
    size_t i;
    int cut;

    // The addresses come from the boot loader and are only used if every byte read lies at or
    // below ARCH_EARLY_PHYS_MAX (what the boot-time map covers). They are physical addresses, read
    // through phys_to_virt. The loader is trusted about where they point (not checked against RAM,
    // so a bad one could read device memory); only how much is read is bounded.
    if (info == 0 || info > ARCH_EARLY_PHYS_MAX - (BOOT_INFO_BYTES - 1))
    {
        return;
    }
    const uint32_t *mbi = phys_to_virt(info);
    flags = mbi[MULTIBOOT_INFO_FLAGS];
    cmdline = mbi[MULTIBOOT_INFO_CMDLINE_FIELD];
    if (!(flags & MULTIBOOT_INFO_CMDLINE) || cmdline == 0 || cmdline > ARCH_EARLY_PHYS_MAX - (BOOT_ARGS_SIZE - 1))
    {
        return;
    }

    cut = boot_args_copy(line, sizeof(line), phys_to_virt(cmdline));
    boot_args_parse(line, &args);
    // Nothing reads the line after the parse, so no copy of it stays on the stack.
    for (i = 0; i < sizeof(line); i++)
    {
        clear[i] = 0;
    }
    if (args.loglevel >= 0)
    {
        klog_set_console_level(args.loglevel);
    }
    if (args.bad_loglevel)
    {
        klog_warn("boot", "loglevel: unknown value ignored (err, warn, info, debug or 0-3)");
    }
    if (args.initcall_debug)
    {
        if (IS_ENABLED(CONFIG_INITCALL_DEBUG))
        {
            initcall_debug = 1;
        }
        else
        {
            klog_warn("boot", "initcall_debug: not in this build (CONFIG_INITCALL_DEBUG)");
        }
    }
    if (args.bad_strace)
    {
        klog_warn("boot", "strace: a program name longer than %d characters ignored", BOOT_ARGS_STRACE_SIZE - 1);
    }
    if (args.bad_ata_slow)
    {
        klog_warn("boot", "ata_slow: value ignored (1-%d)", BOOT_ARGS_ATA_SLOW_MAX);
    }
    if (args.ata_slow)
    {
#if IS_ENABLED(CONFIG_TEST_HOOKS)
        ata_slow_kcycles = args.ata_slow;
#else
        klog_warn("boot", "ata_slow: not in this build (CONFIG_TEST_HOOKS)");
#endif
    }
    if (args.bad_fault)
    {
        klog_warn("boot", "fault: value ignored (ud, df or text)");
    }
    if (args.fault)
    {
#if IS_ENABLED(CONFIG_TEST_HOOKS)
        boot_test_fault = args.fault;
#else
        klog_warn("boot", "fault: not in this build (CONFIG_TEST_HOOKS)");
#endif
    }
    if (args.strace[0])
    {
#if IS_ENABLED(CONFIG_SYSCALL_TRACE)
        for (i = 0; i < sizeof(boot_args_strace); i++)
        {
            boot_args_strace[i] = args.strace[i];
        }
#else
        klog_warn("boot", "strace: not in this build (CONFIG_SYSCALL_TRACE)");
#endif
    }
    // The name was part of the line: no copy of it stays on the stack either.
    clear = args.strace;
    for (i = 0; i < sizeof(args.strace); i++)
    {
        clear[i] = 0;
    }
    if (cut)
    {
        klog_warn("boot", "command line cut: longer than %d bytes or a byte that isn't printable ASCII",
                  BOOT_ARGS_SIZE - 1);
    }
}
