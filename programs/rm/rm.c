#include "rorthox.h"

// rm file...: removes each file in turn (syscall 20); stops at the first error.
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        int res = rorthox_unlink(argv[i]);
        if (res < 0)
        {
            return res;
        }
    }
    return 0;
}
