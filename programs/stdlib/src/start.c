#include "rorthox.h"
#include "tap.h"

extern int main(int argc, char **argv);

void c_start()
{
    struct process_arguments arguments;
    rorthox_process_get_arguments(&arguments);
    

    // Syscall 9 takes no status, so the status goes to the debug log: "# exit <status> <argv0>".
    int res = main(arguments.argc, arguments.argv);
    tap_note_string("exit", res, arguments.argc > 0 ? arguments.argv[0] : "?");
}
