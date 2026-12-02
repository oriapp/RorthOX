#include "isr80h.h"
#include "syscall.h"

typedef intptr_t (*syscall_entry_t)(void);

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

// eax comes straight from ring 3: refuse any number past the table (the unsigned compare also refuses
// negative numbers) and any slot without a handler (a row left out of the build). Both return 0 until O2.
intptr_t syscall_dispatch(int number)
{
    if ((uint32_t)number >= SYSCALL_COUNT || !syscall_table[number])
    {
        return 0;
    }
    return syscall_table[number]();
}
