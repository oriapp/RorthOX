#include "isr80h.h"
#include "syscall.h"
#include "trace.h"
#include "pledge.h"

typedef intptr_t (*syscall_entry_t)(const struct syscall_args *args);

// One slot per row of include/rorthox/syscalls.tbl; a row without a handler in this build
// leaves its slot empty.
static const syscall_entry_t syscall_table[SYSCALL_COUNT] = {
#define X(nr, name) [nr] = syscall_entry_##name,
    SYSCALL_LIST(X)
#undef X
};

const char *const syscall_names[SYSCALL_COUNT] = {
#define X(nr, name) [nr] = #name,
    SYSCALL_LIST(X)
#undef X
};

// How many argument words each syscall takes (0 for an empty slot; a 64-bit argument is two), for
// gdb, the docs and the panic line.
const uint8_t syscall_nargs[SYSCALL_COUNT] = {
#define X(nr, name) [nr] = SYSCALL_NWORDS_##name,
    SYSCALL_LIST(X)
#undef X
};

// eax comes straight from ring 3: refuse any number past the table (the unsigned compare also refuses
// negative numbers) and any slot without a handler (a row this profile leaves out, e.g. 26 and 27 in
// release, or a retired row with profile `none`). Both return -ENOSYS.
// The arguments are already in args (arch_syscall_args); only the tracer reads user memory here,
// through the checked copies.
// A traced process (trace.c) gets a log line before the call, for any number, and one after it
// if the call returns; a call that ends the process or switches tasks has only the first.
// A call outside the process's promises (syscall 30, pledge.c) ends the process before its handler.
intptr_t syscall_dispatch(const struct syscall_args *args)
{
    int traced = trace_current();
    if (traced)
    {
        trace_enter(args);
    }

    intptr_t result = -ENOSYS;
    if (args->nr < SYSCALL_COUNT && syscall_table[args->nr])
    {
        pledge_check(args->nr);
        result = syscall_table[args->nr](args);
    }

    if (traced)
    {
        trace_exit(args, result);
    }
    return result;
}
