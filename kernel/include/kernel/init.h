#ifndef _KERNEL_INIT_H
#define _KERNEL_INIT_H

#include "kconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

// A subsystem's start function: 0 when it is ready, else a negative status (logged, boot goes on).
typedef int (*initcall_t)(void);

// One entry of the initcall table (kernel/arch/i686/linker.ld collects them between __initcall_start and
// __initcall_end). name is the function's name with CONFIG_INITCALL_DEBUG, else 0; the field is
// there in every profile so an entry is always 8 bytes, the size linker.ld checks.
struct initcall
{
    initcall_t fn;
    const char *name;
};

#if IS_ENABLED(CONFIG_INITCALL_DEBUG)
#define __initcall_name(fn) #fn
#else
#define __initcall_name(fn) 0
#endif

#define __define_initcall(fn, level)                                        \
    static const struct initcall __initcall_##fn                            \
        __attribute__((used, aligned(4), section(".initcall" #level ".init"))) = { fn, __initcall_name(fn) }

// The levels (Linux's numbers). do_initcalls runs level 1 first; inside a level, link order
// (kernel/Kbuild) decides.
#define core_initcall(fn) __define_initcall(fn, 1)
#define subsys_initcall(fn) __define_initcall(fn, 4)
#define fs_initcall(fn) __define_initcall(fn, 5)
#define device_initcall(fn) __define_initcall(fn, 6)
#define late_initcall(fn) __define_initcall(fn, 7)

// Set by boot_args_init when the command line has initcall_debug (only with
// CONFIG_INITCALL_DEBUG): do_initcalls then logs each call, its result and its time.
extern int initcall_debug;

// Runs every initcall once, level by level. Call once from kernel_main with IF=0, after the heap
// and before tss_init, paging and the first task.
void do_initcalls(void);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_INIT_H
