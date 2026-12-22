#ifndef _KERNEL_BOOT_ARGS_H
#define _KERNEL_BOOT_ARGS_H

#include <stddef.h>
#include <stdint.h>
#include "include/kernel/kconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

// Bytes of the boot loader's command line the kernel keeps, the terminating NUL included.
#define BOOT_ARGS_SIZE 128
// Bytes of a strace= program name, the terminating NUL included.
#define BOOT_ARGS_STRACE_SIZE 32
// Highest ata_slow= value: thousands of TSC cycles per ATA pause, a few ms on a 2-4 GHz CPU.
// Boot reads pay it too, so a typo can't stall the boot for minutes.
#define BOOT_ARGS_ATA_SLOW_MAX 10000
// fault= values (a test-build word): the CPU fault arch_test_fault raises in ring 0 at boot.
#define BOOT_FAULT_UD 1 // fault=ud: ud2, an invalid opcode (#UD)
#define BOOT_FAULT_DF 2 // fault=df: a kernel stack overflow, a double fault (#DF) on x86-64
#define BOOT_FAULT_TEXT 3 // fault=text: a write to the kernel's code, a page fault on x86-64

// Multiboot 1 information (spec 0.6.96, 3.3): flags at offset 0, cmdline at offset 16.
// Flags bit 2 says cmdline holds the physical address of a NUL-terminated string.
#define MULTIBOOT_INFO_FLAGS 0
#define MULTIBOOT_INFO_CMDLINE_FIELD 4
#define MULTIBOOT_INFO_CMDLINE (1u << 2)

// What the command line asked for.
struct boot_args
{
    int loglevel;     // KLOG_ERR .. KLOG_DEBUG from the last valid loglevel= word, or -1: none
    int bad_loglevel; // loglevel= words whose value is none of err warn info debug 0 1 2 3
    int initcall_debug; // 1 when a word is initcall_debug, else 0
    char strace[BOOT_ARGS_STRACE_SIZE]; // the name of the last strace=<program> word that fits, or ""
    int bad_strace;   // strace= words whose name is longer than BOOT_ARGS_STRACE_SIZE - 1
    uint32_t ata_slow; // 1 .. BOOT_ARGS_ATA_SLOW_MAX from the last valid ata_slow= word, or 0: none
    int bad_ata_slow;  // ata_slow= words whose value is empty, not decimal digits, 0 or too large
    int fault;         // BOOT_FAULT_* from the last valid fault= word, or 0: none
    int bad_fault;     // fault= words whose value is none of ud, df and text
};

// The program the syscall tracer traces wherever it starts (kernel/isr80h/trace.c), "" for none:
// the last strace= word's name, set by boot_args_init. Only a build with CONFIG_SYSCALL_TRACE has it.
#if IS_ENABLED(CONFIG_SYSCALL_TRACE)
extern char boot_args_strace[BOOT_ARGS_STRACE_SIZE];
#endif

// Test hook for disk.c's ata_pause: thousands of TSC cycles each ATA pause also spins, from the
// last valid ata_slow= word, set by boot_args_init (0: none). Only a build with CONFIG_TEST_HOOKS
// has it.
#if IS_ENABLED(CONFIG_TEST_HOOKS)
extern uint32_t ata_slow_kcycles;
// Test hook for kernel_main: the BOOT_FAULT_* of the last valid fault= word (0: none).
extern int boot_test_fault;
#endif

// The physical address of the Multiboot information, 0 when there is none (boot sector path).
// kernel.asm's multiboot_entry writes it before .bss is cleared; boot_args_init and
// boot_memmap_init read it.
extern uint32_t multiboot_info_addr;

// Copies the command line at src into dst (size bytes) and NUL-terminates it (size 0: returns 1
// and touches neither). Reads
// at most size bytes of src and stops at its NUL or at the first byte outside 0x20..0x7E.
// Returns 0 when the whole line fit, 1 when it was cut (too long, or a byte that isn't printable
// ASCII); a word the cut went through is dropped, so a cut never makes a new valid word.
int boot_args_copy(char *dst, size_t size, const char *src);

// Reads the words of cmdline (NUL-terminated, split on spaces, quotes are ordinary characters).
// Every word counts, the first one too: QEMU's -kernel puts the kernel path there, GRUB 2 doesn't.
// Only loglevel=<err|warn|info|debug|0..3>, initcall_debug, strace=<program>, ata_slow=<n> and
// fault=<ud|df|text> do something; other words are ignored.
void boot_args_parse(const char *cmdline, struct boot_args *args);

// Reads the Multiboot command line, if the kernel was started through multiboot_entry and the
// loader gave one, and applies it (loglevel= sets the console level of the kernel log,
// initcall_debug turns on do_initcalls' log lines, or warns in a build without them, strace= names
// the program the syscall tracer traces, or warns in a build without it, ata_slow= slows every
// ATA pause for the disk tests, or warns in a build without test hooks; fault= likewise names the
// fault kernel_main raises). Call
// once with IF=0 and paging off, before kheap_init, after which the heap may hand out what a loader
// left in usable memory. QEMU puts its command line right after .bss (a
// wider .bss clear or a lower boot stack would wipe it). A loader that puts either under the
// boot stack may lose it before this runs: the level then stays, nothing reads past the bounds.
// The line is not kept after the parse.
void boot_args_init(void);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_BOOT_ARGS_H
