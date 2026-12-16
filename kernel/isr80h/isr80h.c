#include "isr80h.h"
#include "syscall.h"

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

// How many argument words each syscall takes (0 for an empty slot), for the dispatcher and gdb.
const uint8_t syscall_nargs[SYSCALL_COUNT] = {
#define X(nr, name) [nr] = SYSCALL_NARGS_##name,
    SYSCALL_LIST(X)
#undef X
};

// The result of a syscall whose arguments can't be read: the row's bad-args value.
static const intptr_t syscall_bad_args[SYSCALL_COUNT] = {
#define X(nr, name) [nr] = SYSCALL_BAD_ARGS_##name,
    SYSCALL_LIST(X)
#undef X
};

// eax comes straight from ring 3: refuse any number past the table (the unsigned compare also refuses
// negative numbers) and any slot without a handler (a row left out of the build). Both return 0 until O2.
// Only then is the row's argument count looked at: its words are read from the caller's stack into
// args->arg; a syscall without arguments reads nothing and looks up no task.
intptr_t syscall_dispatch(struct syscall_args *args)
{
    if (args->nr >= SYSCALL_COUNT || !syscall_table[args->nr])
    {
        return 0;
    }
    int count = syscall_nargs[args->nr];
    if (count > 0 && syscall_get_args(task_current(), count, args->arg) < 0)
    {
        return syscall_bad_args[args->nr];
    }
    return syscall_table[args->nr](args);
}
