#include "rorthox.h"

extern int main(int argc, char **argv);
// start.asm calls it.
int c_start(void);

// Returns main's status; _start passes it to syscall 9, and the kernel logs it.
int c_start(void)
{
    struct process_arguments arguments;
    rorthox_environment_load();
    rorthox_process_get_arguments(&arguments);
    return main(arguments.argc, arguments.argv);
}
